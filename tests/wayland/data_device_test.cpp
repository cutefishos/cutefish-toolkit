// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <wayland-client.h>
#include <wayland-server.h>

#include "fractional-scale-v1-server-protocol.h"
#include "text-input-unstable-v3-server-protocol.h"
#include "viewporter-server-protocol.h"
#include "xdg-shell-server-protocol.h"

#include "base/dbus.h"
#include "base/event_loop.h"
#include "base/strings.h"
#include "base/url.h"
#include "ui/drag.h"
#include "wayland/connection.h"
#include "wayland/data_device.h"
#include "wayland/shell_surface.h"
#include "wayland/text_input.h"

using namespace cutefish;
using namespace cutefish::ui;

namespace {

// Every global a ShellSurface and a DataDevice need, on a thread of its own.
// Requests are not answered, but each object they create gets a resource,
// so events can name it.
class FakeCompositor
{
public:
    FakeCompositor()
    {
        int fds[2];
        socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds);
        clientFd = fds[1];
        m_display = wl_display_create();
        m_wakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        m_wakeSource = wl_event_loop_add_fd(wl_display_get_event_loop(m_display), m_wakeFd, WL_EVENT_READABLE,
                                            runTasks, this);
        global(&wl_compositor_interface, 4);
        global(&xdg_wm_base_interface, 1);
        global(&wp_viewporter_interface, 1);
        global(&wp_fractional_scale_manager_v1_interface, 1);
        global(&wl_seat_interface, 7);
        global(&wl_data_device_manager_interface, 3);
        global(&zwp_text_input_manager_v3_interface, 1);
        m_client = wl_client_create(m_display, fds[0]);
        m_thread = std::thread([this] {
            wl_event_loop* loop = wl_display_get_event_loop(m_display);
            while (!m_stop) {
                wl_event_loop_dispatch(loop, 10);
                wl_display_flush_clients(m_display);
            }
        });
    }

    ~FakeCompositor()
    {
        m_stop = true;
        m_thread.join();
        wl_display_destroy_clients(m_display);
        wl_event_source_remove(m_wakeSource);
        wl_display_destroy(m_display);
        close(m_wakeFd);
    }

    // Runs on the compositor's thread, with the resources made so far.
    void post(std::function<void(FakeCompositor&)> task)
    {
        {
            std::lock_guard lock(m_mutex);
            m_tasks.push_back(std::move(task));
        }
        const uint64_t one = 1;
        (void)!write(m_wakeFd, &one, sizeof one);
    }

    wl_resource* last(const wl_interface& interface) const
    {
        const auto it = m_resources.find(interface.name);
        return it == m_resources.end() || it->second.empty() ? nullptr : it->second.back();
    }

    wl_resource* create(const wl_interface& interface, int version, uint32_t id)
    {
        wl_resource* resource = wl_resource_create(m_client, &interface, version, id);
        wl_resource_set_dispatcher(resource, dispatch, nullptr, this, nullptr);
        m_resources[interface.name].push_back(resource);
        return resource;
    }

    // The wl_data_offer requests the client sent: set_actions with its
    // mask and preferred action, finish as {0, 0}.
    std::vector<std::pair<uint32_t, uint32_t>> offerRequests() const
    {
        std::lock_guard lock(m_mutex);
        return m_offerRequests;
    }

    // The types the client's data sources offer.
    std::vector<std::string> sourceTypes() const
    {
        std::lock_guard lock(m_mutex);
        return m_sourceTypes;
    }

    TextInputState surrounding() const
    {
        std::lock_guard lock(m_mutex);
        return m_surrounding;
    }

    int clientFd = -1;
    std::atomic<int> transferFd = -1;

private:
    struct Global
    {
        FakeCompositor* self;
        const wl_interface* interface;
    };

    void global(const wl_interface* interface, int version)
    {
        m_globals.push_back(std::make_unique<Global>(Global{this, interface}));
        wl_global_create(m_display, interface, version, m_globals.back().get(), bind);
    }

    static void bind(wl_client*, void* data, uint32_t version, uint32_t id)
    {
        const auto* global = static_cast<const Global*>(data);
        global->self->create(*global->interface, int(version), id);
    }

    static int dispatch(const void*, void* object, uint32_t, const wl_message* message, wl_argument* arguments)
    {
        auto* resource = static_cast<wl_resource*>(object);
        static_cast<FakeCompositor*>(wl_resource_get_user_data(resource))->createObjects(resource, message, arguments);
        return 0;
    }

    void createObjects(wl_resource* resource, const wl_message* message, wl_argument* arguments)
    {
        if (std::string_view(message->name) == "set_surrounding_text") {
            std::lock_guard lock(m_mutex);
            m_surrounding.surroundingText = arguments[0].s;
            m_surrounding.cursor = arguments[1].i;
            m_surrounding.anchor = arguments[2].i;
        }
        if (wl_resource_instance_of(resource, &wl_data_offer_interface, nullptr)) {
            std::lock_guard lock(m_mutex);
            if (std::string_view(message->name) == "set_actions")
                m_offerRequests.emplace_back(arguments[0].u, arguments[1].u);
            else if (std::string_view(message->name) == "receive")
                transferFd = arguments[1].h;
            else if (std::string_view(message->name) == "finish")
                m_offerRequests.emplace_back(0, 0);
        }
        if (wl_resource_instance_of(resource, &wl_data_source_interface, nullptr)
            && std::string_view(message->name) == "offer") {
            std::lock_guard lock(m_mutex);
            m_sourceTypes.push_back(arguments[0].s);
        }
        int index = 0;
        for (const char* c = message->signature; *c; ++c) {
            if (*c == '?' || (*c >= '0' && *c <= '9'))
                continue;
            if (*c == 'n' && message->types[index])
                create(*message->types[index], wl_resource_get_version(resource), arguments[index].n);
            ++index;
        }
    }

    static int runTasks(int fd, uint32_t, void* data)
    {
        auto* self = static_cast<FakeCompositor*>(data);
        uint64_t count;
        (void)!read(fd, &count, sizeof count);
        std::vector<std::function<void(FakeCompositor&)>> tasks;
        {
            std::lock_guard lock(self->m_mutex);
            tasks.swap(self->m_tasks);
        }
        for (const auto& task : tasks)
            task(*self);
        return 0;
    }

    wl_display* m_display = nullptr;
    wl_client* m_client = nullptr;
    int m_wakeFd = -1;
    wl_event_source* m_wakeSource = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_stop = false;
    mutable std::mutex m_mutex;
    TextInputState m_surrounding;
    std::vector<std::function<void(FakeCompositor&)>> m_tasks;
    std::vector<std::pair<uint32_t, uint32_t>> m_offerRequests;
    std::vector<std::string> m_sourceTypes;
    std::vector<std::unique_ptr<Global>> m_globals;
    std::map<std::string, std::vector<wl_resource*>> m_resources;
};

class DragTarget final : public wayland::ShellSurface::Delegate
{
public:
    void configure(int, int, const WindowStates&) override {}
    void scaleChanged(double) override {}
    void closeRequested() override {}
    void frameDone() override {}
    void presented(uint64_t, uint32_t) override {}
    void discarded() override {}
    void pointerEnter(double, double) override {}
    void pointerLeave() override {}
    void pointerMotion(double, double) override {}
    void pointerButton(MouseButton, bool, uint32_t) override {}
    void pointerScroll(const ScrollEvent&) override {}
    void pointerHold() override {}
    void keyboardEnter() override {}
    void keyboardLeave() override {}
    void key(const KeyEvent&, bool) override {}
    void textInput(const TextInputEvent&) override {}

    uint32_t dragEnter(double, double, DropOffer* offer, uint32_t) override
    {
        ++entered;
        this->offer = offer;
        return answer;
    }
    uint32_t dragMotion(double, double, uint32_t) override
    {
        ++moved;
        return answer;
    }
    void dragLeave() override { ++left; }
    uint32_t drop() override
    {
        if (receive)
            offer->read("text/uri-list", receive);
        picked = offer ? offer->action() : NoAction;
        return takenDropAction(answer, picked);
    }

    std::function<void(std::string)> receive;
    uint32_t answer = 0;
    DropOffer* offer = nullptr;
    uint32_t picked = NoAction;
    int entered = 0;
    int moved = 0;
    int left = 0;
};

// Waits until the compositor ran what was posted and the client read what
// it sent.
void settle(FakeCompositor& compositor, wl_display* display)
{
    auto done = std::make_shared<std::atomic<bool>>(false);
    compositor.post([done](FakeCompositor&) { *done = true; });
    for (int i = 0; i < 100 && !*done; ++i)
        wl_display_roundtrip(display);
    // The handlers of the events read here may send requests; the second
    // roundtrip has the compositor read them.
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
}

// A drag offer from a source allowing copy, move and ask, entering the
// last surface.
void enterWithOffer(FakeCompositor& compositor)
{
    compositor.post([](FakeCompositor& self) {
        wl_resource* device = self.last(wl_data_device_interface);
        wl_resource* surface = self.last(wl_surface_interface);
        if (!device || !surface)
            return;
        wl_resource* offer = self.create(wl_data_offer_interface, wl_resource_get_version(device), 0);
        wl_data_device_send_data_offer(device, offer);
        wl_data_offer_send_offer(offer, "text/uri-list");
        wl_data_offer_send_source_actions(offer, CopyAction | MoveAction | AskAction);
        wl_data_offer_send_action(offer, NoAction);
        wl_data_device_send_enter(device, 1, surface, wl_fixed_from_int(10), wl_fixed_from_int(10), offer);
    });
}

// The document portal's file transfers, as a sandboxed target uses them.
class FakePortal
{
public:
    explicit FakePortal(base::EventLoop& loop)
        : m_bus(base::dbus::Connection::open(base::dbus::Connection::Bus::Session, &loop))
        , m_object(m_bus.get(), "/org/freedesktop/portal/documents", "org.freedesktop.portal.FileTransfer")
    {
        m_object.addMethod("StartTransfer", [this](const base::dbus::VariantMap& options) {
            writable = options.at("writable").get<bool>();
            return std::string("key");
        });
        m_object.addMethod("AddFiles", [this](const std::string& key, const std::vector<base::dbus::UnixFd>& fds,
                                              const base::dbus::VariantMap&) {
            EXPECT_EQ(key, "key");
            calls.push_back(fds.size());
            for (const base::dbus::UnixFd& fd : fds)
                files.push_back(std::filesystem::read_symlink("/proc/self/fd/" + std::to_string(fd.fd())));
        });
        m_object.publish();
        ready = m_bus->requestName("org.freedesktop.portal.Documents");
    }

    bool ready = false;
    std::optional<bool> writable;
    std::vector<size_t> calls;
    std::vector<std::string> files;

private:
    std::unique_ptr<base::dbus::Connection> m_bus;
    base::dbus::Object m_object;
};

class FileTransferTest : public testing::Test
{
protected:
    void SetUp() override
    {
        std::string pattern = std::filesystem::temp_directory_path() / "file-transfer-XXXXXX";
        ASSERT_TRUE(mkdtemp(pattern.data()));
        directory = std::filesystem::canonical(pattern);
        connection = wayland::Connection::openFd(loop, compositor.clientFd);
        ASSERT_TRUE(connection);
        ASSERT_TRUE(connection->dataDevice());
        shell = std::make_unique<wayland::ShellSurface>(*connection, &target);
        connection->flush();
        settle(compositor, connection->display());
    }

    void TearDown() override { std::filesystem::remove_all(directory); }

    std::vector<std::string> makeFiles(int count)
    {
        std::vector<std::string> paths;
        for (int i = 0; i < count; ++i) {
            paths.push_back(directory / ("a file " + std::to_string(i)));
            std::ofstream(paths.back()) << i;
        }
        return paths;
    }

    static MimeData list(const std::vector<std::string>& paths)
    {
        std::vector<std::string> urls;
        for (const std::string& path : paths)
            urls.push_back(base::url::fromLocalFile(path));
        MimeData data;
        data.setUrls(urls);
        return data;
    }

    // What the last source sends in the type.
    std::string receive(const char* type)
    {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) < 0)
            return "no pipe";
        compositor.post([type, fd = fds[1]](FakeCompositor& self) {
            wl_data_source_send_send(self.last(wl_data_source_interface), type, fd);
            close(fd);
        });
        settle(compositor, connection->display());
        std::optional<std::string> received;
        bool done = false;
        wayland::readFromPipe(loop, fds[0], [&](std::optional<std::string> data) {
            received = std::move(data);
            done = true;
        });
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done && std::chrono::steady_clock::now() < end) {
            loop.dispatch();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done ? received.value_or("failed") : "timed out";
    }

    std::filesystem::path directory;
    FakeCompositor compositor;
    base::EventLoop loop;
    std::unique_ptr<wayland::Connection> connection;
    DragTarget target;
    std::unique_ptr<wayland::ShellSurface> shell;
};

using Types = std::vector<std::string>;

} // namespace

// A window destroyed while a drag is over it hears nothing more of the drag.
TEST(DataDeviceTest, DragForgetsAWindowThatGoes)
{
    FakeCompositor compositor;
    base::EventLoop loop;
    std::unique_ptr<wayland::Connection> connection = wayland::Connection::openFd(loop, compositor.clientFd);
    ASSERT_TRUE(connection);
    ASSERT_TRUE(connection->dataDevice());

    DragTarget target;
    auto shell = std::make_unique<wayland::ShellSurface>(*connection, &target);
    connection->flush();
    settle(compositor, connection->display());

    compositor.post([](FakeCompositor& self) {
        wl_resource* device = self.last(wl_data_device_interface);
        wl_resource* surface = self.last(wl_surface_interface);
        if (!device || !surface)
            return;
        wl_resource* offer = self.create(wl_data_offer_interface, wl_resource_get_version(device), 0);
        wl_data_device_send_data_offer(device, offer);
        wl_data_device_send_enter(device, 1, surface, wl_fixed_from_int(10), wl_fixed_from_int(10), offer);
    });
    settle(compositor, connection->display());
    ASSERT_EQ(target.entered, 1);

    shell.reset();
    compositor.post([](FakeCompositor& self) {
        wl_resource* device = self.last(wl_data_device_interface);
        wl_data_device_send_motion(device, 2, wl_fixed_from_int(20), wl_fixed_from_int(20));
        wl_data_device_send_leave(device);
    });
    settle(compositor, connection->display());
    EXPECT_EQ(target.moved, 0);
    EXPECT_EQ(target.left, 0);
}

// A target taking a copy or a move tells the compositor both and its
// preference, and drops with the action the compositor picked.
TEST(DataDeviceTest, TargetOffersEveryActionItTakesAndDropsWithThePick)
{
    FakeCompositor compositor;
    base::EventLoop loop;
    std::unique_ptr<wayland::Connection> connection = wayland::Connection::openFd(loop, compositor.clientFd);
    ASSERT_TRUE(connection);
    ASSERT_TRUE(connection->dataDevice());

    DragTarget target;
    target.answer = dropActions(CopyAction | MoveAction, MoveAction);
    auto shell = std::make_unique<wayland::ShellSurface>(*connection, &target);
    connection->flush();
    settle(compositor, connection->display());

    enterWithOffer(compositor);
    settle(compositor, connection->display());
    ASSERT_EQ(target.entered, 1);
    using Requests = std::vector<std::pair<uint32_t, uint32_t>>;
    EXPECT_EQ(compositor.offerRequests(), (Requests{{CopyAction | MoveAction, MoveAction}}));
    EXPECT_EQ(target.offer->action(), uint32_t(NoAction));

    // A copy key held: the compositor picks the copy.
    compositor.post([](FakeCompositor& self) {
        wl_data_offer_send_action(self.last(wl_data_offer_interface), CopyAction);
        wl_data_device_send_motion(self.last(wl_data_device_interface), 2, wl_fixed_from_int(12),
                                   wl_fixed_from_int(12));
    });
    settle(compositor, connection->display());
    EXPECT_EQ(target.offer->action(), uint32_t(CopyAction));
    EXPECT_EQ(compositor.offerRequests().size(), 1u);

    compositor.post([](FakeCompositor& self) { wl_data_device_send_drop(self.last(wl_data_device_interface)); });
    settle(compositor, connection->display());
    EXPECT_EQ(target.picked, uint32_t(CopyAction));
    EXPECT_EQ(compositor.offerRequests(), (Requests{{CopyAction | MoveAction, MoveAction}, {0, 0}}));
}

// A target answering one action offers just that one, as before.
TEST(DataDeviceTest, ASingleActionIsBothTheMaskAndThePreference)
{
    FakeCompositor compositor;
    base::EventLoop loop;
    std::unique_ptr<wayland::Connection> connection = wayland::Connection::openFd(loop, compositor.clientFd);
    ASSERT_TRUE(connection);

    DragTarget target;
    target.answer = CopyAction;
    auto shell = std::make_unique<wayland::ShellSurface>(*connection, &target);
    connection->flush();
    settle(compositor, connection->display());

    enterWithOffer(compositor);
    settle(compositor, connection->display());
    ASSERT_EQ(target.entered, 1);
    using Requests = std::vector<std::pair<uint32_t, uint32_t>>;
    EXPECT_EQ(compositor.offerRequests(), (Requests{{CopyAction, CopyAction}}));

    // The preference the source does not allow is dropped, the rest stays.
    target.answer = dropActions(CopyAction | MoveAction, MoveAction);
    compositor.post([](FakeCompositor& self) {
        wl_data_offer_send_source_actions(self.last(wl_data_offer_interface), CopyAction);
        wl_data_device_send_motion(self.last(wl_data_device_interface), 2, wl_fixed_from_int(12),
                                   wl_fixed_from_int(12));
    });
    settle(compositor, connection->display());
    EXPECT_EQ(compositor.offerRequests(), (Requests{{CopyAction, CopyAction}, {CopyAction, NoAction}}));
}

TEST(TextInputTest, LongPastesKeepTheSelectionAndWholeCharactersWithinTheWireLimit)
{
    FakeCompositor compositor;
    base::EventLoop loop;
    auto connection = wayland::Connection::openFd(loop, compositor.clientFd);
    ASSERT_TRUE(connection);
    ASSERT_TRUE(connection->textInput());
    DragTarget target;
    wayland::ShellSurface shell(*connection, &target);
    connection->flush();
    settle(compositor, connection->display());
    compositor.post([](FakeCompositor& self) {
        zwp_text_input_v3_send_enter(self.last(zwp_text_input_v3_interface), self.last(wl_surface_interface));
    });
    settle(compositor, connection->display());

    TextInputState state;
    for (int i = 0; i < 1350; ++i)
        state.surroundingText += "魚";
    state.cursor = 2010;
    state.anchor = 2013;
    connection->textInput()->update(&shell, &state);
    settle(compositor, connection->display());
    auto sent = compositor.surrounding();
    EXPECT_LE(sent.surroundingText.size(), 4000u);
    EXPECT_TRUE(base::strings::isValidUtf8(sent.surroundingText));
    ASSERT_LE(sent.anchor, sent.surroundingText.size());
    ASSERT_LT(sent.cursor, sent.anchor);
    EXPECT_EQ(sent.surroundingText.substr(sent.cursor, sent.anchor - sent.cursor), "魚");

    state.cursor = 4020;
    state.anchor = 21;
    connection->textInput()->update(&shell, &state);
    settle(compositor, connection->display());
    sent = compositor.surrounding();
    EXPECT_EQ(sent.surroundingText.size(), 3999u);
    EXPECT_EQ(sent.cursor, 3999u);
    EXPECT_EQ(sent.anchor, 0u);

    state.cursor = state.anchor = state.surroundingText.size();
    connection->textInput()->update(&shell, &state);
    settle(compositor, connection->display());
    sent = compositor.surrounding();
    EXPECT_FALSE(sent.surroundingText.empty());
    EXPECT_LE(sent.surroundingText.size(), 4000u);
    EXPECT_EQ(sent.cursor, sent.surroundingText.size());
    EXPECT_EQ(sent.anchor, sent.cursor);

    state.anchor = 0;
    connection->textInput()->update(&shell, &state);
    settle(compositor, connection->display());
    sent = compositor.surrounding();
    EXPECT_TRUE(sent.surroundingText.empty());
    EXPECT_EQ(sent.cursor, 0u);
    EXPECT_EQ(sent.anchor, 0u);
}

TEST(DataDeviceTest, ClipboardSourceGetsABlockingWriter)
{
    FakeCompositor compositor;
    base::EventLoop loop;
    auto connection = wayland::Connection::openFd(loop, compositor.clientFd);
    ASSERT_TRUE(connection);
    ASSERT_TRUE(connection->dataDevice());
    connection->flush();
    settle(compositor, connection->display());

    compositor.post([](FakeCompositor& self) {
        wl_resource* device = self.last(wl_data_device_interface);
        wl_resource* offer = self.create(wl_data_offer_interface, wl_resource_get_version(device), 0);
        wl_data_device_send_data_offer(device, offer);
        wl_data_offer_send_offer(offer, "text/plain");
        wl_data_device_send_selection(device, offer);
    });
    settle(compositor, connection->display());
    std::string received;
    connection->dataDevice()->requestSelection([&](std::string text) { received = std::move(text); });
    settle(compositor, connection->display());
    const int fd = compositor.transferFd.exchange(-1);
    ASSERT_GE(fd, 0);
    EXPECT_EQ(fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
    EXPECT_EQ(write(fd, "first", 5), 5);
    loop.dispatch();
    EXPECT_TRUE(received.empty());
    EXPECT_EQ(write(fd, "second", 6), 6);
    close(fd);
    loop.dispatch();
    EXPECT_EQ(received, "firstsecond");
}

TEST(DataDeviceTest, DropFinishesAfterTheSourceClosesTheTransfer)
{
    FakeCompositor compositor;
    base::EventLoop loop;
    auto connection = wayland::Connection::openFd(loop, compositor.clientFd);
    ASSERT_TRUE(connection);
    DragTarget target;
    target.answer = CopyAction;
    std::string received;
    target.receive = [&](std::string data) { received = std::move(data); };
    auto shell = std::make_unique<wayland::ShellSurface>(*connection, &target);
    connection->flush();
    settle(compositor, connection->display());
    enterWithOffer(compositor);
    settle(compositor, connection->display());
    compositor.post([](FakeCompositor& self) {
        wl_data_offer_send_action(self.last(wl_data_offer_interface), CopyAction);
        wl_data_device_send_drop(self.last(wl_data_device_interface));
    });
    settle(compositor, connection->display());
    const int fd = compositor.transferFd.exchange(-1);
    ASSERT_GE(fd, 0);
    EXPECT_EQ(fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
    EXPECT_EQ(compositor.offerRequests().size(), 1u);
    const std::string data = "file:///photo.png";
    EXPECT_EQ(write(fd, data.data(), data.size()), ssize_t(data.size()));
    close(fd);
    loop.dispatch();
    settle(compositor, connection->display());
    EXPECT_EQ(received, data);
    using Requests = std::vector<std::pair<uint32_t, uint32_t>>;
    EXPECT_EQ(compositor.offerRequests(), (Requests{{CopyAction, CopyAction}, {0, 0}}));
}

// Files dragged out reach a target that cannot open their paths, more of
// them than one message carries.
TEST_F(FileTransferTest, DraggedFilesGoThroughThePortal)
{
    FakePortal portal(loop);
    ASSERT_TRUE(portal.ready);
    const std::vector<std::string> paths = makeFiles(20);
    DragSource source;
    source.mimeTypes = {"text/uri-list", "application/vnd.portal.filetransfer"};
    source.data = [&](const std::string& type) { return *list(paths).data(type); };
    ASSERT_TRUE(connection->dataDevice()->startDrag(shell.get(), std::move(source), nullptr, 1));
    settle(compositor, connection->display());
    EXPECT_EQ(compositor.sourceTypes(),
              (Types{"text/uri-list", "application/vnd.portal.filetransfer", "application/vnd.portal.files"}));

    EXPECT_EQ(receive("application/vnd.portal.filetransfer"), "key");
    EXPECT_EQ(portal.calls, (std::vector<size_t>{16, 4}));
    EXPECT_EQ(portal.files, paths);
    EXPECT_EQ(portal.writable, true);
    EXPECT_EQ(receive("text/uri-list"), *list(paths).data("text/uri-list"));
}

// A list may be costly to make, such as files written for the drop, so one
// whose source did not ask for the portal is made only for a target.
TEST_F(FileTransferTest, AListIsNotMadeBeforeATargetAsks)
{
    FakePortal portal(loop);
    ASSERT_TRUE(portal.ready);
    const std::vector<std::string> paths = makeFiles(1);
    int made = 0;
    DragSource source;
    source.mimeTypes = {"text/uri-list"};
    source.data = [&](const std::string& type) {
        ++made;
        return *list(paths).data(type);
    };
    ASSERT_TRUE(connection->dataDevice()->startDrag(shell.get(), std::move(source), nullptr, 1));
    settle(compositor, connection->display());
    EXPECT_EQ(made, 0);
    EXPECT_EQ(compositor.sourceTypes(), Types{"text/uri-list"});
    EXPECT_EQ(receive("text/uri-list"), *list(paths).data("text/uri-list"));
    EXPECT_EQ(made, 1);
}

TEST_F(FileTransferTest, CopiedFilesGoThroughThePortal)
{
    FakePortal portal(loop);
    ASSERT_TRUE(portal.ready);
    std::vector<std::string> paths = makeFiles(3);
    // The portal refuses what cannot be read; the rest still goes.
    std::filesystem::permissions(paths.back(), std::filesystem::perms::none);
    connection->dataDevice()->set(list(paths));
    paths.pop_back();
    settle(compositor, connection->display());
    EXPECT_EQ(compositor.sourceTypes(),
              (Types{"text/uri-list", "application/vnd.portal.filetransfer", "application/vnd.portal.files"}));
    // The application's own view of the clipboard holds what it set.
    EXPECT_EQ(connection->dataDevice()->mimeTypes(), Types{"text/uri-list"});
    EXPECT_EQ(receive("application/vnd.portal.files"), "key");
    EXPECT_EQ(portal.files, paths);

    // A file gone since does not hold back the others.
    std::filesystem::remove(paths.front());
    portal.files.clear();
    EXPECT_EQ(receive("application/vnd.portal.filetransfer"), "key");
    EXPECT_EQ(portal.files, Types{paths.back()});
    std::filesystem::remove(paths.back());
    EXPECT_EQ(receive("application/vnd.portal.filetransfer"), "");
}

// A link or a remote file has no descriptor to pass, so only the list goes out.
TEST_F(FileTransferTest, OtherUrlsAreNotOfferedThroughThePortal)
{
    FakePortal portal(loop);
    ASSERT_TRUE(portal.ready);
    MimeData data;
    data.setUrls({base::url::fromLocalFile(makeFiles(1).front()), "sftp://host/file"});
    connection->dataDevice()->set(data);
    settle(compositor, connection->display());
    EXPECT_EQ(compositor.sourceTypes(), Types{"text/uri-list"});
}

// The portal starts with the first transfer, so files copied before that can
// still be pasted into a sandboxed application started later.
TEST_F(FileTransferTest, APortalNotRunningYetIsOfferedWhenTheBusCanStartIt)
{
    base::dbus::Connection* bus = base::dbus::Connection::session(&loop);
    ASSERT_TRUE(bus);
    const Types names = bus->call(bus->newMethodCall("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                     "org.freedesktop.DBus", "ListActivatableNames"))
                            .value<Types>()
                            .value_or(Types());
    Types expected{"text/uri-list"};
    if (std::find(names.begin(), names.end(), "org.freedesktop.portal.Documents") != names.end())
        expected.insert(expected.end(), {"application/vnd.portal.filetransfer", "application/vnd.portal.files"});
    connection->dataDevice()->set(list(makeFiles(1)));
    settle(compositor, connection->display());
    EXPECT_EQ(compositor.sourceTypes(), expected);
}
