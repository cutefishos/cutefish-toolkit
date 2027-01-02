// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

#include "base/appimage.h"
#include "base/application_registry.h"
#include "base/event_loop.h"
#include "base/file.h"
#include "base/paths.h"

using namespace cutefish::base;
namespace fs = std::filesystem;

namespace {

class TempDir
{
public:
    TempDir()
    {
        std::string pattern = (fs::temp_directory_path() / "cutefish-appimage-test-XXXXXX").string();
        char* made = mkdtemp(pattern.data());
        if (made)
            m_path = made;
    }

    ~TempDir()
    {
        if (!m_path.empty()) {
            std::error_code error;
            fs::remove_all(m_path, error);
        }
    }

    const std::string& path() const { return m_path; }

private:
    std::string m_path;
};

bool waitForChange(EventLoop& loop, ApplicationRegistry& registry, std::chrono::milliseconds timeout)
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

std::string makeElfStub(bool type2)
{
    Elf64_Ehdr ehdr{};
    ehdr.e_ident[EI_MAG0] = ELFMAG0;
    ehdr.e_ident[EI_MAG1] = ELFMAG1;
    ehdr.e_ident[EI_MAG2] = ELFMAG2;
    ehdr.e_ident[EI_MAG3] = ELFMAG3;
    ehdr.e_ident[EI_CLASS] = ELFCLASS64;
    ehdr.e_ident[EI_DATA] = ELFDATA2LSB;
    ehdr.e_ident[EI_VERSION] = EV_CURRENT;
    if (type2) {
        ehdr.e_ident[8] = 'A';
        ehdr.e_ident[9] = 'I';
        ehdr.e_ident[10] = 0x02;
    }
    ehdr.e_shoff = sizeof(Elf64_Ehdr);
    ehdr.e_shentsize = sizeof(Elf64_Shdr);
    ehdr.e_shnum = 1;

    std::string stub(sizeof(Elf64_Ehdr) + sizeof(Elf64_Shdr), '\0');
    std::memcpy(stub.data(), &ehdr, sizeof(ehdr));
    return stub;
}

bool buildTestAppImage(const std::string& appDir, const std::string& outFile)
{
    const std::string mksquashfs = paths::findExecutable("mksquashfs");
    if (mksquashfs.empty())
        return false;

    const std::string sqfsPath = outFile + ".sqfs";
    const pid_t pid = fork();
    if (pid < 0)
        return false;
    if (pid == 0) {
        execl(mksquashfs.c_str(), mksquashfs.c_str(), appDir.c_str(), sqfsPath.c_str(), "-noappend", "-quiet",
              static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return false;

    const auto sqfsBytes = file::read(sqfsPath);
    std::error_code error;
    fs::remove(sqfsPath, error);
    if (!sqfsBytes)
        return false;

    const std::string stub = makeElfStub(true);
    std::ofstream out(outFile, std::ios::binary | std::ios::trunc);
    out.write(stub.data(), static_cast<std::streamsize>(stub.size()));
    out.write(sqfsBytes->data(), static_cast<std::streamsize>(sqfsBytes->size()));
    return out.good();
}

} // namespace

TEST(AppImageTest, PathRecognition)
{
    EXPECT_EQ(appimage::appImagePath("/Applications/Editor.AppImage"), "/Applications/Editor.AppImage");
    EXPECT_EQ(appimage::appImagePath("/a/b/../Tool.appimage/"), "/a/Tool.appimage");
    EXPECT_EQ(appimage::appImagePath("/a/.AppImage"), "");
    EXPECT_EQ(appimage::appImagePath("/a/Editor.AppImage.bak"), "");
    EXPECT_EQ(appimage::appImagePath("/a/Editor.app"), "");
}

TEST(AppImageTest, FallbackWithoutSquashfs)
{
    TempDir dir;
    const std::string plain = dir.path() + "/NotElf.AppImage";
    ASSERT_TRUE(file::writeAtomically(plain, "not an elf"));
    EXPECT_FALSE(appimage::isAppImage(plain));
    EXPECT_FALSE(appimage::read(plain));

    const std::string elfOnly = dir.path() + "/Minimal.AppImage";
    ASSERT_TRUE(file::writeAtomically(elfOnly, makeElfStub(false)));
    EXPECT_FALSE(appimage::isAppImage(elfOnly));
    const auto entry = appimage::read(elfOnly);
    ASSERT_TRUE(entry);
    EXPECT_TRUE(entry->appImage);
    EXPECT_TRUE(entry->isStandalone());
    EXPECT_FALSE(entry->bundle);
    EXPECT_EQ(entry->name, "Minimal");
    EXPECT_EQ(entry->id, elfOnly);
    EXPECT_EQ(entry->path, elfOnly);
    EXPECT_EQ(entry->icon, "");
    EXPECT_EQ(entry->commandForArguments({"/tmp/a.txt"}), (std::vector<std::string>{elfOnly, "/tmp/a.txt"}));
}

TEST(AppImageTest, ExtractsDesktopIconAndRegistersInApplications)
{
    if (paths::findExecutable("mksquashfs").empty())
        GTEST_SKIP() << "mksquashfs not installed";

    TempDir dir;
    const std::string appDir = dir.path() + "/AppDir";
    fs::create_directories(appDir + "/usr/share/icons/hicolor/scalable/apps");

    const std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\"></svg>\n";
    ASSERT_TRUE(file::writeAtomically(appDir + "/usr/share/icons/hicolor/scalable/apps/demo.svg", svg));
    fs::create_symlink("usr/share/icons/hicolor/scalable/apps/demo.svg", appDir + "/.DirIcon");
    ASSERT_TRUE(file::writeAtomically(
            appDir + "/demo.desktop",
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Demo App\n"
            "Name[zh_CN]=示例应用\n"
            "Comment=Test AppImage\n"
            "Icon=demo\n"
            "Exec=demo %F\n"
            "TryExec=nonexistent-binary\n"
            "StartupWMClass=demo-wm\n"
            "MimeType=text/plain;\n"));

    const std::string desktopDir = dir.path() + "/desktop";
    const std::string appsDir = dir.path() + "/Applications";
    fs::create_directories(desktopDir);
    fs::create_directories(appsDir);

    const std::string imagePath = appsDir + "/Demo.AppImage";
    ASSERT_TRUE(buildTestAppImage(appDir, imagePath));
    EXPECT_TRUE(appimage::isAppImage(imagePath));

    const auto entryEn = appimage::read(imagePath, "en_US");
    ASSERT_TRUE(entryEn);
    EXPECT_EQ(entryEn->name, "Demo App");
    EXPECT_EQ(entryEn->comment, "Test AppImage");
    EXPECT_EQ(entryEn->startupWMClass, "demo-wm");
    EXPECT_EQ(entryEn->tryExec, "");
    EXPECT_TRUE(entryEn->shouldShow());
    ASSERT_FALSE(entryEn->icon.empty());
    EXPECT_TRUE(entryEn->icon.ends_with(".svg"));
    EXPECT_EQ(file::read(entryEn->icon), svg);

    // Second read hits cache and respects a different language.
    const auto entryZh = appimage::read(imagePath, "zh_CN");
    ASSERT_TRUE(entryZh);
    EXPECT_EQ(entryZh->name, "示例应用");
    EXPECT_EQ(entryZh->icon, entryEn->icon);

    EventLoop loop;
    auto registry = ApplicationRegistry::create(loop, {desktopDir}, {appsDir});
    ASSERT_TRUE(waitForChange(loop, *registry, std::chrono::seconds(5)));

    ASSERT_EQ(registry->applications().size(), 1u);
    EXPECT_EQ(registry->applications().front()->id, imagePath);
    EXPECT_EQ(registry->applications().front()->icon, entryEn->icon);
    EXPECT_EQ(registry->installedById(imagePath), registry->applications().front());
    EXPECT_EQ(registry->resolveWindow("", "", imagePath, "Demo.AppImage"), registry->applications().front());
}
