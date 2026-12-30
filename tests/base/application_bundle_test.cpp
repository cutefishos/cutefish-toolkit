// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

#include "base/application_bundle.h"
#include "base/application_registry.h"
#include "base/event_loop.h"
#include "base/file.h"

using namespace cutefish::base;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

static constexpr const char* kHandler = R"([Desktop Entry]
Type=Application
Name=Bundle Runner
Exec=runner --open %f
MimeType=application/x-apple-app;
NoDisplay=true
)";

static std::string infoPlist(const std::string& name, const std::string& icon)
{
    return R"(<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key>
	<string>)" + name + R"(</string>
	<key>CFBundleName</key>
	<string>)" + name + R"(</string>
	<key>CFBundleIconFile</key>
	<string>)" + icon + R"(</string>
</dict>
</plist>
)";
}

static bool makeBundle(const std::string& path, const std::string& name, const std::string& icon = "AppIcon")
{
    std::error_code error;
    fs::create_directories(path + "/Contents/MacOS", error);
    fs::create_directories(path + "/Contents/Resources", error);
    return file::writeAtomically(path + "/Contents/Info.plist", infoPlist(name, icon))
            && file::writeAtomically(path + "/Contents/Resources/AppIcon.icns", "icns");
}

static bool waitForChange(EventLoop& loop, ApplicationRegistry& registry, std::chrono::milliseconds timeout)
{
    bool changed = false;
    Subscription subscription = registry.changed.connect([&] {
        changed = true;
        loop.quit();
    });
    const int timer = loop.startTimer(timeout, false, [&loop] { loop.quit(); });
    loop.run();
    loop.stopTimer(timer);
    return changed;
}

TEST(ApplicationBundleTest, FindsTheBundleOfAPath)
{
    EXPECT_EQ(bundle::bundlePath("/a/Editor.app/"), "/a/Editor.app");
    EXPECT_EQ(bundle::bundlePath("/a/b/../Editor.app"), "/a/Editor.app");
    EXPECT_EQ(bundle::bundlePath("/a/.app"), "");
    EXPECT_EQ(bundle::bundlePath("/a/Editor.apps"), "");
    EXPECT_EQ(bundle::bundleOfProgram("/a/Editor.app/Contents/MacOS/Editor"), "/a/Editor.app");
    EXPECT_EQ(bundle::bundleOfProgram("/a/Editor.app/Contents/Helpers/Tool"), "");
    EXPECT_EQ(bundle::bundleOfProgram("/a/Contents/MacOS/Editor"), "");
    EXPECT_EQ(bundle::bundleOfProgram("/usr/bin/editor"), "");
}

TEST(ApplicationBundleTest, ReadsABundleAsAnEntry)
{
    file::TemporaryDirectory directory(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(directory.isValid());
    const std::string path = directory.path() + "/My Editor.app";
    ASSERT_TRUE(makeBundle(path, "Editor 100%"));

    // With nothing to run it, it keeps its name and icon and has no command.
    const auto unhandled = bundle::read(path, DesktopEntry());
    ASSERT_TRUE(unhandled);
    EXPECT_EQ(unhandled->name, "Editor 100%");
    EXPECT_EQ(unhandled->icon, path + "/Contents/Resources/AppIcon.icns");
    EXPECT_EQ(unhandled->exec, "");
    EXPECT_FALSE(unhandled->shouldShow({}));

    const auto handler = DesktopEntry::parse("runner", "/x/runner.desktop", kHandler, "en_US");
    ASSERT_TRUE(handler);
    const auto entry = bundle::read(path + "/", *handler);
    ASSERT_TRUE(entry);
    EXPECT_TRUE(entry->bundle);
    EXPECT_EQ(entry->id, path);
    EXPECT_EQ(entry->path, path);
    EXPECT_EQ(entry->name, "Editor 100%");
    EXPECT_EQ(entry->icon, path + "/Contents/Resources/AppIcon.icns");
    EXPECT_EQ(entry->command(), (std::vector<std::string>{"runner", "--open", path}));
    EXPECT_EQ(entry->commandForArguments({"/a/b.txt", "/a/c d.txt"}),
              (std::vector<std::string>{"runner", "--open", path, "/a/b.txt", "/a/c d.txt"}));
    EXPECT_TRUE(entry->mimeTypes.empty());
    EXPECT_TRUE(entry->shouldShow());
    EXPECT_TRUE(entry->startupNotify);

    // An agent application starts without launch feedback.
    ASSERT_TRUE(file::writeAtomically(path + "/Contents/Info.plist", R"(<plist version="1.0">
<dict>
	<key>CFBundleName</key>
	<string>Agent</string>
	<key>LSUIElement</key>
	<true/>
</dict>
</plist>
)"));
    EXPECT_FALSE(bundle::read(path, *handler)->startupNotify);

    // A missing icon is none, and a bundle without a list is no application.
    ASSERT_TRUE(makeBundle(path, "Editor", "Missing.icns"));
    EXPECT_EQ(bundle::read(path, *handler)->icon, "");
    fs::remove(path + "/Contents/Info.plist");
    EXPECT_FALSE(bundle::read(path, *handler));
}

TEST(ApplicationBundleTest, OpensItsDocumentTypes)
{
    file::TemporaryDirectory directory(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(directory.isValid());
    const std::string path = directory.path() + "/Viewer.app";
    ASSERT_TRUE(makeBundle(path, "Viewer"));
    ASSERT_TRUE(file::writeAtomically(path + "/Contents/Info.plist", R"(<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
	<key>CFBundleName</key>
	<string>Viewer</string>
	<key>CFBundleDocumentTypes</key>
	<array>
		<dict>
			<key>LSItemContentTypes</key>
			<array>
				<string>public.plain-text</string>
				<string>public.image</string>
				<string>public.data</string>
				<string>org.example.sketch</string>
			</array>
			<key>CFBundleTypeExtensions</key>
			<array><string>csv</string></array>
		</dict>
		<dict>
			<key>CFBundleTypeExtensions</key>
			<array><string>pdf</string><string>*</string></array>
			<key>CFBundleTypeMIMETypes</key>
			<string>application/x-pdf</string>
		</dict>
		<dict>
			<key>CFBundleTypeRole</key>
			<string>None</string>
			<key>LSItemContentTypes</key>
			<array><string>public.audio</string></array>
		</dict>
		<dict>
			<key>LSHandlerRank</key>
			<string>None</string>
			<key>CFBundleTypeExtensions</key>
			<array><string>zip</string></array>
		</dict>
	</array>
	<key>UTExportedTypeDeclarations</key>
	<array>
		<dict>
			<key>UTTypeIdentifier</key>
			<string>org.example.sketch</string>
			<key>UTTypeConformsTo</key>
			<array><string>public.data</string><string>public.text</string></array>
			<key>UTTypeTagSpecification</key>
			<dict>
				<key>public.filename-extension</key>
				<array><string>md</string><string>zip</string></array>
				<key>public.mime-type</key>
				<string>application/x-no-such-type</string>
			</dict>
		</dict>
	</array>
</dict>
</plist>
)"));

    const auto handler = DesktopEntry::parse("runner", "/x/runner.desktop", kHandler, "en_US");
    ASSERT_TRUE(handler);
    const auto entry = bundle::read(path, *handler);
    ASSERT_TRUE(entry);
    // shared-mime-info has these on every system the desktop runs on.
    EXPECT_EQ(entry->mimeTypes,
              (std::vector<std::string>{"text/plain", "image/*", "text/markdown", "text/csv", "application/pdf"}));

    EXPECT_TRUE(bundle::opensType(*entry, "text/plain"));
    EXPECT_TRUE(bundle::opensType(*entry, "text/x-csrc"));
    EXPECT_TRUE(bundle::opensType(*entry, "image/png"));
    EXPECT_TRUE(bundle::opensType(*entry, "application/x-pdf"));
    EXPECT_FALSE(bundle::opensType(*entry, "audio/mpeg"));
    EXPECT_FALSE(bundle::opensType(*entry, "application/zip"));
    EXPECT_FALSE(bundle::opensType(*entry, "application/octet-stream"));
    EXPECT_FALSE(bundle::opensType(*entry, "imagex/png"));
    EXPECT_TRUE(entry->categories.empty());
}

TEST(ApplicationBundleTest, IsATerminalWithTheShellRole)
{
    file::TemporaryDirectory directory(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(directory.isValid());
    const std::string path = directory.path() + "/Shell.app";
    ASSERT_TRUE(makeBundle(path, "Shell"));
    ASSERT_TRUE(file::writeAtomically(path + "/Contents/Info.plist", R"(<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
	<key>CFBundleName</key>
	<string>Shell</string>
	<key>CFBundleDocumentTypes</key>
	<array>
		<dict>
			<key>CFBundleTypeRole</key>
			<string>Shell</string>
			<key>LSHandlerRank</key>
			<string>None</string>
			<key>LSItemContentTypes</key>
			<array><string>public.unix-executable</string></array>
		</dict>
	</array>
</dict>
</plist>
)"));

    const auto handler = DesktopEntry::parse("runner", "/x/runner.desktop", kHandler, "en_US");
    ASSERT_TRUE(handler);
    const auto entry = bundle::read(path, *handler);
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->categories, (std::vector<std::string>{"TerminalEmulator"}));
}

// The URL schemes it opens are the scheme handler types desktop entries
// list, in lower case; a URL type it only describes opens nothing, nor does
// the file scheme.
TEST(ApplicationBundleTest, OpensItsUrlSchemes)
{
    file::TemporaryDirectory directory(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(directory.isValid());
    const std::string path = directory.path() + "/Browser.app";
    ASSERT_TRUE(makeBundle(path, "Browser"));
    ASSERT_TRUE(file::writeAtomically(path + "/Contents/Info.plist", R"(<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
	<key>CFBundleName</key>
	<string>Browser</string>
	<key>CFBundleDocumentTypes</key>
	<array>
		<dict>
			<key>CFBundleTypeRole</key>
			<string>Viewer</string>
			<key>LSItemContentTypes</key>
			<array><string>public.html</string></array>
		</dict>
	</array>
	<key>CFBundleURLTypes</key>
	<array>
		<dict>
			<key>CFBundleURLName</key>
			<string>Web site URL</string>
			<key>CFBundleURLSchemes</key>
			<array><string>http</string><string>HTTPS</string><string>http</string></array>
		</dict>
		<dict>
			<key>CFBundleURLSchemes</key>
			<array><string>mailto</string><string>not a scheme</string><string></string><string>File</string></array>
		</dict>
		<dict>
			<key>LSHandlerRank</key>
			<string>None</string>
			<key>CFBundleURLSchemes</key>
			<array><string>ftp</string></array>
		</dict>
		<dict>
			<key>CFBundleTypeRole</key>
			<string>None</string>
			<key>CFBundleURLSchemes</key>
			<array><string>file</string></array>
		</dict>
	</array>
</dict>
</plist>
)"));

    const auto handler = DesktopEntry::parse("runner", "/x/runner.desktop", kHandler, "en_US");
    ASSERT_TRUE(handler);
    const auto entry = bundle::read(path, *handler);
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->mimeTypes, (std::vector<std::string>{"text/html", "x-scheme-handler/http",
                                                          "x-scheme-handler/https", "x-scheme-handler/mailto"}));
    EXPECT_TRUE(bundle::opensType(*entry, "x-scheme-handler/https"));
    EXPECT_FALSE(bundle::opensType(*entry, "x-scheme-handler/ftp"));
}

TEST(ApplicationBundleTest, ListsInstalledBundlesWhenAnEntryRunsThem)
{
    file::TemporaryDirectory applications(fs::temp_directory_path().string(), "cutefish-test-");
    file::TemporaryDirectory bundles(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(applications.isValid() && bundles.isValid());
    const std::string installed = bundles.path() + "/Editor.app";
    ASSERT_TRUE(makeBundle(installed, "Editor"));
    ASSERT_TRUE(makeBundle(bundles.path() + "/Folder/Nested.app", "Nested"));

    EventLoop loop;
    std::unique_ptr<ApplicationRegistry> registry =
            ApplicationRegistry::create(loop, {applications.path()}, {bundles.path()});
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    // Known by name and icon, as to what shows a pinned one, yet no
    // application to run.
    EXPECT_TRUE(registry->applications().empty());
    ASSERT_TRUE(registry->byPath(installed));
    EXPECT_EQ(registry->byPath(installed)->name, "Editor");
    EXPECT_EQ(registry->byPath(installed)->exec, "");
    // One still running is its window's application all the same.
    EXPECT_EQ(registry->resolveWindow("org.example.Editor", "", installed + "/Contents/MacOS/Editor", "Editor"),
              registry->byPath(installed));

    ASSERT_TRUE(file::writeAtomically(applications.path() + "/runner.desktop", kHandler));
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    ASSERT_EQ(registry->applications().size(), 1u);
    const auto entry = registry->applications().front();
    EXPECT_EQ(entry->path, installed);
    EXPECT_EQ(registry->byId(installed), entry);
    EXPECT_EQ(registry->installedById(installed), entry);
    EXPECT_EQ(registry->byPath(installed + "/"), entry);

    // Its program is the bundle's, whatever the window calls itself, and a
    // helper window names the bundle by its path; no other window matches.
    EXPECT_EQ(registry->resolveWindow("org.example.Editor", "", installed + "/Contents/MacOS/Editor", "Editor"),
              entry);
    EXPECT_EQ(registry->resolveWindow(installed, "", "/usr/libexec/helper", "helper"), entry);
    EXPECT_EQ(registry->resolveWindow("Editor.app", "", "/usr/libexec/helper", "helper"), nullptr);
    EXPECT_EQ(registry->resolveWindow("Editor", "Editor", "/usr/bin/editor", "editor"), nullptr);

    fs::rename(installed, bundles.path() + "/Renamed.app");
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    ASSERT_EQ(registry->applications().size(), 1u);
    EXPECT_EQ(registry->applications().front()->path, bundles.path() + "/Renamed.app");
    EXPECT_FALSE(registry->installedById(installed));

    // Taken out of the Applications folders, as into the Trash, it is
    // installed no more.
    fs::rename(bundles.path() + "/Renamed.app", applications.path() + "/Renamed.app");
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    EXPECT_TRUE(registry->applications().empty());
    EXPECT_FALSE(registry->installedById(bundles.path() + "/Renamed.app"));
    EXPECT_FALSE(registry->installedById(applications.path() + "/Renamed.app"));
}

TEST(ApplicationBundleTest, ListsBundlesOfEveryApplicationsFolder)
{
    file::TemporaryDirectory applications(fs::temp_directory_path().string(), "cutefish-test-");
    file::TemporaryDirectory user(fs::temp_directory_path().string(), "cutefish-test-");
    file::TemporaryDirectory system(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(applications.isValid() && user.isValid() && system.isValid());
    ASSERT_TRUE(file::writeAtomically(applications.path() + "/runner.desktop", kHandler));
    ASSERT_TRUE(makeBundle(user.path() + "/Editor.app", "Editor"));
    ASSERT_TRUE(makeBundle(system.path() + "/Staged/Editor.app", "Editor"));
    ASSERT_TRUE(makeBundle(system.path() + "/Staged/Viewer.app", "Viewer"));

    EventLoop loop;
    std::unique_ptr<ApplicationRegistry> registry =
            ApplicationRegistry::create(loop, {applications.path()}, {user.path(), system.path() + "/Later"});
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    ASSERT_EQ(registry->applications().size(), 1u);
    EXPECT_EQ(registry->applications().front()->path, user.path() + "/Editor.app");

    // A folder made later is seen.
    fs::rename(system.path() + "/Staged", system.path() + "/Later");
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));

    // Each copy is an application of its own, the user's first.
    std::vector<std::string> paths;
    for (const auto& entry : registry->entries()) {
        if (entry->bundle)
            paths.push_back(entry->path);
    }
    EXPECT_EQ(paths, (std::vector<std::string>{user.path() + "/Editor.app", system.path() + "/Later/Editor.app",
                                                system.path() + "/Later/Viewer.app"}));
    EXPECT_EQ(registry->applications().size(), 3u);
    EXPECT_TRUE(registry->installedById(system.path() + "/Later/Viewer.app"));
}

TEST(ApplicationBundleTest, ListsABundleWrittenInPlaceOnceItsInfoAppears)
{
    file::TemporaryDirectory applications(fs::temp_directory_path().string(), "cutefish-test-");
    file::TemporaryDirectory bundles(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(applications.isValid() && bundles.isValid());
    ASSERT_TRUE(file::writeAtomically(applications.path() + "/runner.desktop", kHandler));

    EventLoop loop;
    std::unique_ptr<ApplicationRegistry> registry =
            ApplicationRegistry::create(loop, {applications.path()}, {bundles.path()});
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    EXPECT_TRUE(registry->applications().empty());

    // As a recursive copy writes it: the folders first, the files into them.
    const std::string copied = bundles.path() + "/Copied.app";
    ASSERT_TRUE(fs::create_directory(copied));
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    EXPECT_TRUE(registry->applications().empty());
    ASSERT_TRUE(fs::create_directory(copied + "/Contents"));
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    EXPECT_TRUE(registry->applications().empty());
    std::ofstream(copied + "/Contents/Info.plist") << infoPlist("Copied", "AppIcon");
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    ASSERT_EQ(registry->applications().size(), 1u);
    EXPECT_EQ(registry->applications().front()->path, copied);
    EXPECT_EQ(registry->applications().front()->name, "Copied");
}

TEST(ApplicationBundleTest, ReadsOtherBundlesOnAThread)
{
    file::TemporaryDirectory applications(fs::temp_directory_path().string(), "cutefish-test-");
    file::TemporaryDirectory elsewhere(fs::temp_directory_path().string(), "cutefish-test-");
    ASSERT_TRUE(applications.isValid() && elsewhere.isValid());
    ASSERT_TRUE(file::writeAtomically(applications.path() + "/runner.desktop", kHandler));
    const std::string other = elsewhere.path() + "/Image/Editor.app";
    ASSERT_TRUE(makeBundle(other, "Editor"));

    EventLoop loop;
    std::unique_ptr<ApplicationRegistry> registry =
            ApplicationRegistry::create(loop, {applications.path()}, {elsewhere.path() + "/Applications"});
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    EXPECT_TRUE(registry->applications().empty());

    const std::string program = other + "/Contents/MacOS/Editor";
    EXPECT_EQ(registry->resolveWindow("org.example.Editor", "", program, "Editor"), nullptr);
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    const auto entry = registry->resolveWindow("org.example.Editor", "", program, "Editor");
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->path, other);
    EXPECT_TRUE(entry->noDisplay);
    EXPECT_EQ(registry->byId(other), entry);
    EXPECT_FALSE(registry->installedById(other));
    EXPECT_TRUE(registry->applications().empty());

    // Read now when asked to; gone once it is, which the registry sees.
    EXPECT_EQ(registry->readBundle(other)->path, other);
    fs::remove_all(other);
    EXPECT_FALSE(registry->readBundle(other));
    EXPECT_FALSE(registry->readBundle(elsewhere.path()));
    ASSERT_TRUE(waitForChange(loop, *registry, 5s));
    EXPECT_FALSE(registry->byPath(other));
}
