// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "wayland/file_transfer.h"

#include <algorithm>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <iterator>
#include <optional>
#include <system_error>
#include <unistd.h>
#include <utility>

#include "base/dbus.h"
#include "base/event_loop.h"
#include "base/url.h"
#include "wayland/selection.h"

namespace cutefish::ui::wayland {

static constexpr const char* kService = "org.freedesktop.portal.Documents";
static constexpr const char* kPath = "/org/freedesktop/portal/documents";
static constexpr const char* kInterface = "org.freedesktop.portal.FileTransfer";

// The bus limits the descriptors one message may carry.
static constexpr size_t kFilesPerCall = 16;

const char* const kFileTransferMimeTypes[2] = {
    "application/vnd.portal.filetransfer",
    "application/vnd.portal.files",
};

bool isFileTransferType(std::string_view mimeType)
{
    return std::find(std::begin(kFileTransferMimeTypes), std::end(kFileTransferMimeTypes), mimeType)
        != std::end(kFileTransferMimeTypes);
}

std::vector<std::string> transferableFiles(base::EventLoop& loop, const std::string& uriList)
{
    std::vector<std::string> files;
    for (const std::string& url : base::url::parseUriList(uriList)) {
        std::optional<std::string> path = base::url::toLocalFile(url);
        if (!path)
            return {};
        files.push_back(std::move(*path));
    }
    if (files.empty())
        return {};

    base::dbus::Connection* bus = base::dbus::Connection::session(&loop);
    if (!bus)
        return {};
    // Both lists come from the bus itself, which starts the portal for the
    // first transfer.
    for (const char* list : {"ListNames", "ListActivatableNames"}) {
        const base::dbus::Message call = bus->newMethodCall("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                            "org.freedesktop.DBus", list);
        const std::vector<std::string> names = bus->call(call, std::chrono::milliseconds(200))
                                                   .value<std::vector<std::string>>()
                                                   .value_or(std::vector<std::string>());
        if (std::find(names.begin(), names.end(), kService) != names.end())
            return files;
    }
    return {};
}

struct FileTransfers::Transfer
{
    ~Transfer()
    {
        if (fd >= 0)
            close(fd);
    }

    base::dbus::Proxy portal;
    std::vector<std::string> files;
    size_t added = 0;
    int fd = -1;
    std::string key;
    base::dbus::PendingCall call;
};

FileTransfers::FileTransfers(base::EventLoop& loop)
    : m_loop(loop)
{
}

FileTransfers::~FileTransfers() = default;

void FileTransfers::send(const std::vector<std::string>& paths, int fd)
{
    // The portal refuses the whole call for one file it may not read.
    std::vector<std::string> files;
    std::copy_if(paths.begin(), paths.end(), std::back_inserter(files), [](const std::string& path) {
        std::error_code error;
        const bool directory = std::filesystem::is_directory(path, error);
        return access(path.c_str(), directory ? R_OK | X_OK : R_OK) == 0;
    });
    base::dbus::Connection* bus = base::dbus::Connection::session(&m_loop);
    if (!bus || files.empty()) {
        close(fd);
        return;
    }

    const uint64_t id = ++m_nextId;
    Transfer& transfer = *(m_transfers[id] = std::make_unique<Transfer>());
    transfer.portal = base::dbus::Proxy(bus, kService, kPath, kInterface);
    transfer.files = std::move(files);
    transfer.fd = fd;

    // The portal refuses a writable transfer of a file that is not.
    const bool writable = std::all_of(transfer.files.begin(), transfer.files.end(), [](const std::string& path) {
        return access(path.c_str(), W_OK) == 0;
    });
    const base::dbus::VariantMap options{{"writable", writable}, {"autostop", true}};
    base::dbus::PendingCall call = transfer.portal.callAsync("StartTransfer", [this, id](const base::dbus::Reply& reply) {
        const auto it = m_transfers.find(id);
        if (it == m_transfers.end())
            return;
        if (!reply.read(it->second->key)) {
            finish(id, false);
            return;
        }
        addFiles(id);
    }, options);
    keep(id, std::move(call));
}

void FileTransfers::addFiles(uint64_t id)
{
    Transfer& transfer = *m_transfers.at(id);
    if (transfer.added == transfer.files.size()) {
        finish(id, true);
        return;
    }

    std::vector<base::dbus::UnixFd> descriptors;
    const size_t end = std::min(transfer.added + kFilesPerCall, transfer.files.size());
    for (; transfer.added < end; ++transfer.added) {
        const int fd = open(transfer.files[transfer.added].c_str(), O_PATH | O_CLOEXEC);
        if (fd < 0) {
            finish(id, false);
            return;
        }
        descriptors.push_back(base::dbus::UnixFd::adopt(fd));
    }
    base::dbus::PendingCall call = transfer.portal.callAsync("AddFiles", [this, id](const base::dbus::Reply& reply) {
        if (!m_transfers.contains(id))
            return;
        if (reply.isError())
            finish(id, false);
        else
            addFiles(id);
    }, transfer.key, descriptors, base::dbus::VariantMap());
    keep(id, std::move(call));
}

void FileTransfers::keep(uint64_t id, base::dbus::PendingCall call)
{
    // A call that cannot be sent has ended the transfer already.
    if (const auto it = m_transfers.find(id); it != m_transfers.end())
        it->second->call = std::move(call);
}

void FileTransfers::finish(uint64_t id, bool succeeded)
{
    const auto node = m_transfers.extract(id);
    Transfer& transfer = *node.mapped();
    if (succeeded)
        writeToPipe(m_loop, std::exchange(transfer.fd, -1), transfer.key);
}

} // namespace cutefish::ui::wayland
