// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "base/appimage.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include <sqfs/compressor.h>
#include <sqfs/data_reader.h>
#include <sqfs/dir.h>
#include <sqfs/dir_reader.h>
#include <sqfs/error.h>
#include <sqfs/inode.h>
#include <sqfs/io.h>
#include <sqfs/super.h>

#include "base/file.h"
#include "base/hash.h"
#include "base/paths.h"
#include "base/strings.h"

namespace cutefish::base::appimage {

namespace fs = std::filesystem;

static constexpr std::string_view kSuffix = ".appimage";
static constexpr size_t kMaxDesktopBytes = 64 * 1024;
static constexpr size_t kMaxIconBytes = 4 * 1024 * 1024;
static constexpr int kMaxSymlinkDepth = 8;

namespace {

struct SquashfsApi
{
    decltype(&::sqfs_super_read) super_read = nullptr;
    decltype(&::sqfs_compressor_config_init) compressor_config_init = nullptr;
    decltype(&::sqfs_compressor_create) compressor_create = nullptr;
    decltype(&::sqfs_dir_reader_create) dir_reader_create = nullptr;
    decltype(&::sqfs_dir_reader_get_root_inode) dir_reader_get_root_inode = nullptr;
    decltype(&::sqfs_dir_reader_open_dir) dir_reader_open_dir = nullptr;
    decltype(&::sqfs_dir_reader_read) dir_reader_read = nullptr;
    decltype(&::sqfs_dir_reader_find_by_path) dir_reader_find_by_path = nullptr;
    decltype(&::sqfs_data_reader_create) data_reader_create = nullptr;
    decltype(&::sqfs_data_reader_load_fragment_table) data_reader_load_fragment_table = nullptr;
    decltype(&::sqfs_data_reader_read) data_reader_read = nullptr;
    decltype(&::sqfs_free) free = nullptr;

    bool valid() const
    {
        return super_read && compressor_config_init && compressor_create && dir_reader_create
                && dir_reader_get_root_inode && dir_reader_open_dir && dir_reader_read && dir_reader_find_by_path
                && data_reader_create && data_reader_load_fragment_table && data_reader_read && free;
    }
};

template<typename Function>
static Function resolve(void* library, const char* name)
{
    return library ? reinterpret_cast<Function>(dlsym(library, name)) : nullptr;
}

// Opened on first AppImage cache miss so processes that never touch an
// AppImage never map libsquashfs or its compression libraries.
static const SquashfsApi& squashfs()
{
    static const SquashfsApi api = [] {
        SquashfsApi loaded;
        void* handle = dlopen(CUTEFISH_SQUASHFS_LIBRARY, RTLD_LAZY | RTLD_LOCAL);
        if (!handle)
            return loaded;
        loaded.super_read = resolve<decltype(loaded.super_read)>(handle, "sqfs_super_read");
        loaded.compressor_config_init =
                resolve<decltype(loaded.compressor_config_init)>(handle, "sqfs_compressor_config_init");
        loaded.compressor_create = resolve<decltype(loaded.compressor_create)>(handle, "sqfs_compressor_create");
        loaded.dir_reader_create = resolve<decltype(loaded.dir_reader_create)>(handle, "sqfs_dir_reader_create");
        loaded.dir_reader_get_root_inode =
                resolve<decltype(loaded.dir_reader_get_root_inode)>(handle, "sqfs_dir_reader_get_root_inode");
        loaded.dir_reader_open_dir = resolve<decltype(loaded.dir_reader_open_dir)>(handle, "sqfs_dir_reader_open_dir");
        loaded.dir_reader_read = resolve<decltype(loaded.dir_reader_read)>(handle, "sqfs_dir_reader_read");
        loaded.dir_reader_find_by_path =
                resolve<decltype(loaded.dir_reader_find_by_path)>(handle, "sqfs_dir_reader_find_by_path");
        loaded.data_reader_create = resolve<decltype(loaded.data_reader_create)>(handle, "sqfs_data_reader_create");
        loaded.data_reader_load_fragment_table = resolve<decltype(loaded.data_reader_load_fragment_table)>(
                handle, "sqfs_data_reader_load_fragment_table");
        loaded.data_reader_read = resolve<decltype(loaded.data_reader_read)>(handle, "sqfs_data_reader_read");
        loaded.free = resolve<decltype(loaded.free)>(handle, "sqfs_free");
        return loaded;
    }();
    return api;
}

struct OffsetFile
{
    sqfs_file_t base;
    int fd = -1;
    uint64_t offset = 0;
    uint64_t size = 0;

    static void destroy(sqfs_object_t* object)
    {
        auto* self = reinterpret_cast<OffsetFile*>(object);
        if (self->fd >= 0)
            close(self->fd);
        delete self;
    }

    static sqfs_object_t* copy(const sqfs_object_t* orig)
    {
        const auto* self = reinterpret_cast<const OffsetFile*>(orig);
        const int duplicated = dup(self->fd);
        if (duplicated < 0)
            return nullptr;
        return reinterpret_cast<sqfs_object_t*>(create(duplicated, self->offset, self->size));
    }

    static int readAt(sqfs_file_t* file, sqfs_u64 pos, void* buffer, size_t count)
    {
        auto* self = reinterpret_cast<OffsetFile*>(file);
        if (pos > self->size || count > self->size - pos)
            return SQFS_ERROR_OUT_OF_BOUNDS;
        uint8_t* dst = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < count) {
            const ssize_t got = pread(self->fd, dst + done, count - done, static_cast<off_t>(self->offset + pos + done));
            if (got < 0) {
                if (errno == EINTR)
                    continue;
                return SQFS_ERROR_IO;
            }
            if (got == 0)
                return SQFS_ERROR_OUT_OF_BOUNDS;
            done += static_cast<size_t>(got);
        }
        return 0;
    }

    static int writeAt(sqfs_file_t*, sqfs_u64, const void*, size_t) { return SQFS_ERROR_UNSUPPORTED; }

    static sqfs_u64 getSize(const sqfs_file_t* file)
    {
        return reinterpret_cast<const OffsetFile*>(file)->size;
    }

    static int truncateFile(sqfs_file_t*, sqfs_u64) { return SQFS_ERROR_UNSUPPORTED; }

    static OffsetFile* create(int fd, uint64_t offset, uint64_t size)
    {
        auto* file = new OffsetFile();
        file->base.base.destroy = destroy;
        file->base.base.copy = copy;
        file->base.read_at = readAt;
        file->base.write_at = writeAt;
        file->base.get_size = getSize;
        file->base.truncate = truncateFile;
        file->fd = fd;
        file->offset = offset;
        file->size = size;
        return file;
    }
};

struct Extracted
{
    std::string desktop;
    std::string iconData;
    std::string iconExtension;
};

} // namespace

static bool preadExact(int fd, void* buffer, size_t size, uint64_t offset)
{
    uint8_t* dst = static_cast<uint8_t*>(buffer);
    size_t done = 0;
    while (done < size) {
        const ssize_t got = pread(fd, dst + done, size - done, static_cast<off_t>(offset + done));
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (got == 0)
            return false;
        done += static_cast<size_t>(got);
    }
    return true;
}

static bool hasElfMagic(const uint8_t header[64])
{
    return header[EI_MAG0] == ELFMAG0 && header[EI_MAG1] == ELFMAG1 && header[EI_MAG2] == ELFMAG2
            && header[EI_MAG3] == ELFMAG3;
}

static bool hasType2Magic(const uint8_t header[64])
{
    return hasElfMagic(header) && header[8] == 'A' && header[9] == 'I' && header[10] == 0x02;
}

// End of the ELF runtime inside a Type 2 AppImage, where the SquashFS superblock begins.
static std::optional<uint64_t> findSquashfsOffset(int fd, uint64_t fileSize)
{
    uint8_t header[64];
    if (fileSize < sizeof(header) || !preadExact(fd, header, sizeof(header), 0))
        return std::nullopt;
    if (!hasType2Magic(header) || header[EI_DATA] != ELFDATA2LSB)
        return std::nullopt;

    uint64_t elfEnd = 0;
    if (header[EI_CLASS] == ELFCLASS64) {
        Elf64_Ehdr ehdr{};
        std::memcpy(&ehdr, header, sizeof(ehdr));
        if (ehdr.e_shoff != 0 && ehdr.e_shnum != 0 && ehdr.e_shentsize != 0) {
            elfEnd = ehdr.e_shoff + uint64_t(ehdr.e_shnum) * ehdr.e_shentsize;
        } else if (ehdr.e_phoff != 0 && ehdr.e_phnum != 0 && ehdr.e_phentsize >= sizeof(Elf64_Phdr)) {
            for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
                Elf64_Phdr phdr{};
                if (!preadExact(fd, &phdr, sizeof(phdr), ehdr.e_phoff + uint64_t(i) * ehdr.e_phentsize))
                    return std::nullopt;
                elfEnd = std::max(elfEnd, phdr.p_offset + phdr.p_filesz);
            }
        }
    } else if (header[EI_CLASS] == ELFCLASS32) {
        Elf32_Ehdr ehdr{};
        std::memcpy(&ehdr, header, sizeof(ehdr));
        if (ehdr.e_shoff != 0 && ehdr.e_shnum != 0 && ehdr.e_shentsize != 0) {
            elfEnd = ehdr.e_shoff + uint64_t(ehdr.e_shnum) * ehdr.e_shentsize;
        } else if (ehdr.e_phoff != 0 && ehdr.e_phnum != 0 && ehdr.e_phentsize >= sizeof(Elf32_Phdr)) {
            for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
                Elf32_Phdr phdr{};
                if (!preadExact(fd, &phdr, sizeof(phdr), ehdr.e_phoff + uint64_t(i) * ehdr.e_phentsize))
                    return std::nullopt;
                elfEnd = std::max(elfEnd, uint64_t(phdr.p_offset) + phdr.p_filesz);
            }
        }
    }

    if (elfEnd == 0 || elfEnd + sizeof(sqfs_super_t) > fileSize)
        return std::nullopt;

    uint32_t magic = 0;
    if (!preadExact(fd, &magic, sizeof(magic), elfEnd) || magic != SQFS_MAGIC)
        return std::nullopt;
    return elfEnd;
}

static std::string normalizeRelativePath(std::string_view raw)
{
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos < raw.size()) {
        while (pos < raw.size() && raw[pos] == '/')
            ++pos;
        if (pos >= raw.size())
            break;
        const size_t next = raw.find('/', pos);
        const std::string_view part = next == std::string_view::npos ? raw.substr(pos) : raw.substr(pos, next - pos);
        if (part == "..") {
            if (!parts.empty())
                parts.pop_back();
        } else if (part != "." && !part.empty()) {
            parts.push_back(part);
        }
        if (next == std::string_view::npos)
            break;
        pos = next + 1;
    }

    std::string result;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0)
            result += '/';
        result += parts[i];
    }
    return result;
}

static std::optional<std::string> readSquashfsFile(const SquashfsApi& api, sqfs_dir_reader_t* dirReader,
                                                   sqfs_data_reader_t* dataReader, const std::string& initialPath,
                                                   size_t maxBytes)
{
    std::string current = normalizeRelativePath(initialPath);
    for (int depth = 0; depth <= kMaxSymlinkDepth; ++depth) {
        if (current.empty())
            return std::nullopt;

        sqfs_inode_generic_t* inode = nullptr;
        if (api.dir_reader_find_by_path(dirReader, nullptr, current.c_str(), &inode) != 0 || !inode)
            return std::nullopt;

        const uint16_t type = inode->base.type;
        if (type == SQFS_INODE_SLINK || type == SQFS_INODE_EXT_SLINK) {
            const uint32_t targetSize =
                    type == SQFS_INODE_SLINK ? inode->data.slink.target_size : inode->data.slink_ext.target_size;
            std::string target(reinterpret_cast<const char*>(inode->extra), targetSize);
            api.free(inode);

            if (target.empty())
                return std::nullopt;
            if (target.front() == '/') {
                current = normalizeRelativePath(target);
            } else {
                const size_t slash = current.rfind('/');
                const std::string parent = slash == std::string::npos ? std::string() : current.substr(0, slash + 1);
                current = normalizeRelativePath(parent + target);
            }
            continue;
        }

        if (type != SQFS_INODE_FILE && type != SQFS_INODE_EXT_FILE) {
            api.free(inode);
            return std::nullopt;
        }

        const uint64_t fileSize = type == SQFS_INODE_FILE ? inode->data.file.file_size : inode->data.file_ext.file_size;
        if (fileSize == 0 || fileSize > maxBytes) {
            api.free(inode);
            return std::nullopt;
        }

        std::string content(static_cast<size_t>(fileSize), '\0');
        uint64_t done = 0;
        bool ok = true;
        while (done < fileSize) {
            const sqfs_u32 chunk = static_cast<sqfs_u32>(std::min<uint64_t>(fileSize - done, 256 * 1024));
            const sqfs_s32 got = api.data_reader_read(dataReader, inode, done, content.data() + done, chunk);
            if (got <= 0) {
                ok = false;
                break;
            }
            done += static_cast<uint64_t>(got);
        }
        api.free(inode);
        return ok ? std::optional<std::string>(std::move(content)) : std::nullopt;
    }
    return std::nullopt;
}

static std::string detectIconExtension(std::string_view data)
{
    if (data.size() >= 8 && std::memcmp(data.data(), "\x89PNG\r\n\x1a\n", 8) == 0)
        return ".png";
    if (data.size() >= 12 && std::memcmp(data.data(), "RIFF", 4) == 0 && std::memcmp(data.data() + 8, "WEBP", 4) == 0)
        return ".webp";
    if (data.size() >= 3 && static_cast<uint8_t>(data[0]) == 0xff && static_cast<uint8_t>(data[1]) == 0xd8
        && static_cast<uint8_t>(data[2]) == 0xff)
        return ".jpg";

    const std::string_view trimmed = strings::trimmed(data.substr(0, std::min<size_t>(data.size(), 512)));
    if (trimmed.starts_with("<svg") || trimmed.starts_with("<?xml"))
        return ".svg";
    return {};
}

static Extracted extractFromSquashfs(int fd, uint64_t offset, uint64_t fileSize)
{
    Extracted result;
    const SquashfsApi& api = squashfs();
    if (!api.valid())
        return result;

    const int ownedFd = dup(fd);
    if (ownedFd < 0)
        return result;

    sqfs_file_t* sqFile = reinterpret_cast<sqfs_file_t*>(OffsetFile::create(ownedFd, offset, fileSize - offset));
    sqfs_compressor_t* compressor = nullptr;
    sqfs_dir_reader_t* dirReader = nullptr;
    sqfs_data_reader_t* dataReader = nullptr;

    auto cleanup = [&] {
        sqfs_destroy(dataReader);
        sqfs_destroy(dirReader);
        sqfs_destroy(compressor);
        sqfs_destroy(sqFile);
    };

    sqfs_super_t super{};
    if (api.super_read(&super, sqFile) != 0) {
        cleanup();
        return result;
    }

    sqfs_compressor_config_t cfg{};
    if (api.compressor_config_init(&cfg, static_cast<SQFS_COMPRESSOR>(super.compression_id), super.block_size,
                                   SQFS_COMP_FLAG_UNCOMPRESS)
            != 0
        || api.compressor_create(&cfg, &compressor) != 0) {
        cleanup();
        return result;
    }
    if ((super.flags & SQFS_FLAG_COMPRESSOR_OPTIONS) && compressor->read_options
        && compressor->read_options(compressor, sqFile) != 0) {
        cleanup();
        return result;
    }

    dirReader = api.dir_reader_create(&super, compressor, sqFile, 0);
    dataReader = api.data_reader_create(sqFile, super.block_size, compressor, 0);
    if (!dirReader || !dataReader) {
        cleanup();
        return result;
    }
    if (!(super.flags & SQFS_FLAG_NO_FRAGMENTS) && api.data_reader_load_fragment_table(dataReader, &super) != 0) {
        cleanup();
        return result;
    }

    sqfs_inode_generic_t* root = nullptr;
    if (api.dir_reader_get_root_inode(dirReader, &root) != 0 || !root) {
        cleanup();
        return result;
    }
    const int opened = api.dir_reader_open_dir(dirReader, root, 0);
    api.free(root);
    if (opened != 0) {
        cleanup();
        return result;
    }

    std::string desktopFile;
    bool hasDirIcon = false;
    while (true) {
        sqfs_dir_entry_t* entry = nullptr;
        const int status = api.dir_reader_read(dirReader, &entry);
        if (status != 0 || !entry)
            break;
        const std::string name(reinterpret_cast<const char*>(entry->name), size_t(entry->size) + 1);
        api.free(entry);

        if (name == ".DirIcon")
            hasDirIcon = true;
        else if (desktopFile.empty() && name.size() > 8 && name.ends_with(".desktop"))
            desktopFile = name;
    }

    if (!desktopFile.empty()) {
        if (auto desktop = readSquashfsFile(api, dirReader, dataReader, desktopFile, kMaxDesktopBytes))
            result.desktop = std::move(*desktop);
    }

    auto tryIcon = [&](const std::string& candidate) {
        auto data = readSquashfsFile(api, dirReader, dataReader, candidate, kMaxIconBytes);
        if (!data)
            return false;
        std::string extension = detectIconExtension(*data);
        if (extension.empty())
            return false;
        result.iconData = std::move(*data);
        result.iconExtension = std::move(extension);
        return true;
    };

    bool gotIcon = hasDirIcon && tryIcon(".DirIcon");
    if (!gotIcon && !result.desktop.empty()) {
        if (const auto parsed = DesktopEntry::parse("appimage", {}, result.desktop)) {
            const std::string& iconName = parsed->icon;
            if (!iconName.empty() && iconName.find('/') == std::string::npos) {
                const std::vector<std::string> candidates{
                        iconName + ".svg",
                        iconName + ".png",
                        "usr/share/icons/hicolor/scalable/apps/" + iconName + ".svg",
                        "usr/share/icons/hicolor/512x512/apps/" + iconName + ".png",
                        "usr/share/icons/hicolor/256x256/apps/" + iconName + ".png",
                        "usr/share/icons/hicolor/128x128/apps/" + iconName + ".png",
                        "usr/share/pixmaps/" + iconName + ".svg",
                        "usr/share/pixmaps/" + iconName + ".png",
                };
                for (const std::string& candidate : candidates) {
                    if (tryIcon(candidate))
                        break;
                }
            }
        }
    }

    cleanup();
    return result;
}

static std::string execArgument(const std::string& argument)
{
    std::string result;
    for (const char c : argument) {
        if (c == '%')
            result += '%';
        else if (c == ' ' || c == '\t' || c == '\n' || c == '"' || c == '\'' || c == '\\')
            result += '\\';
        result += c;
    }
    return result.empty() ? std::string("\"\"") : result;
}

static std::string fallbackName(const std::string& path)
{
    std::string name = fs::path(path).filename().string();
    if (name.size() > kSuffix.size())
        name.resize(name.size() - kSuffix.size());
    return name;
}

static std::string cacheDirectory()
{
    return paths::cacheHome() + "/cutefish/appimage";
}

static DesktopEntry buildEntry(const std::string& path, const std::string& desktopContents,
                               const std::string& iconPath, const std::string& language)
{
    DesktopEntry entry;
    if (!desktopContents.empty()) {
        if (auto parsed = DesktopEntry::parse(path, path, desktopContents, language))
            entry = std::move(*parsed);
    }

    entry.id = path;
    entry.path = path;
    entry.type = "Application";
    entry.appImage = true;
    entry.bundle = false;
    entry.noDisplay = false;
    entry.hidden = false;
    entry.dbusActivatable = false;
    entry.onlyShowIn.clear();
    entry.notShowIn.clear();
    entry.actions.clear();
    entry.tryExec.clear();
    entry.exec = execArgument(path) + " %F";
    entry.icon = iconPath;
    if (entry.name.empty())
        entry.name = fallbackName(path);
    return entry;
}

std::string appImagePath(const std::string& path)
{
    if (path.empty())
        return {};
    std::error_code error;
    std::string result = fs::absolute(path, error).lexically_normal().string();
    while (result.size() > 1 && result.back() == '/')
        result.pop_back();
    const std::string name = fs::path(result).filename().string();
    if (name.size() <= kSuffix.size())
        return {};
    const std::string lower = strings::toAsciiLower(name);
    if (!lower.ends_with(kSuffix))
        return {};
    return result;
}

bool isAppImage(const std::string& path)
{
    const std::string normalized = appImagePath(path);
    if (normalized.empty())
        return false;
    struct stat st{};
    if (stat(normalized.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    const int fd = open(normalized.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    uint8_t header[64];
    const bool ok = preadExact(fd, header, sizeof(header), 0) && hasType2Magic(header);
    close(fd);
    return ok;
}

std::optional<DesktopEntry> read(const std::string& path, const std::string& language)
{
    const std::string normalized = appImagePath(path);
    if (normalized.empty())
        return std::nullopt;

    struct stat st{};
    if (stat(normalized.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return std::nullopt;

    const int64_t mtimeNs = int64_t(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
    const uint64_t fileSize = static_cast<uint64_t>(st.st_size);
    const std::string stamp = std::to_string(mtimeNs) + " " + std::to_string(fileSize);

    const std::string cacheDir = cacheDirectory();
    const std::string key = CryptographicHash::hashHex(normalized, CryptographicHash::Algorithm::Sha256);
    const std::string metaPath = cacheDir + "/" + key + ".meta";

    if (const auto cached = file::read(metaPath)) {
        const size_t firstNl = cached->find('\n');
        if (firstNl != std::string::npos && std::string_view(*cached).substr(0, firstNl) == stamp) {
            const size_t secondNl = cached->find('\n', firstNl + 1);
            if (secondNl != std::string::npos) {
                const std::string iconFile = cached->substr(firstNl + 1, secondNl - firstNl - 1);
                const std::string iconPath = iconFile.empty() ? std::string() : cacheDir + "/" + iconFile;
                std::error_code error;
                if (iconPath.empty() || fs::is_regular_file(iconPath, error)) {
                    const std::string desktopContents = cached->substr(secondNl + 1);
                    return buildEntry(normalized, desktopContents, iconPath, language);
                }
            }
        }
    }

    const int fd = open(normalized.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;

    uint8_t header[64];
    if (fileSize < sizeof(header) || !preadExact(fd, header, sizeof(header), 0) || !hasElfMagic(header)) {
        close(fd);
        return std::nullopt;
    }

    Extracted extracted;
    if (const auto offset = findSquashfsOffset(fd, fileSize))
        extracted = extractFromSquashfs(fd, *offset, fileSize);
    close(fd);

    std::error_code error;
    fs::create_directories(cacheDir, error);

    std::string iconFile;
    std::string iconPath;
    if (!extracted.iconData.empty() && !extracted.iconExtension.empty()) {
        iconFile = key + extracted.iconExtension;
        iconPath = cacheDir + "/" + iconFile;
        if (!file::writeAtomically(iconPath, extracted.iconData)) {
            iconFile.clear();
            iconPath.clear();
        }
    }

    const std::string meta = stamp + "\n" + iconFile + "\n" + extracted.desktop;
    file::writeAtomically(metaPath, meta);

    return buildEntry(normalized, extracted.desktop, iconPath, language);
}

} // namespace cutefish::base::appimage
