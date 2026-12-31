// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/icon_loader.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "base/file.h"
#include "base/paths.h"
#include "ui/theme.h"

namespace cutefish::ui {

static const char* const kExtensions[] = {".png", ".svg"};
static constexpr const char* kPlateName = "cutefish-application-plate";
// An icon that shows today's date, as the theme's calendar: beside the
// directory of its drawing, one with this suffix holds the same drawing with
// rectangles, the slots, where the weekday and the day go. The index does not
// list that directory, so no other icon loader sees it.
static constexpr const char* kDatedSuffix = "@dated";

// Held over every use of the loader's themes and paths: themeIconPath() is
// called on any thread.
static std::mutex lookupMutex;

// Where icon themes live, first match first.
static std::vector<std::string> iconBases()
{
    std::vector<std::string> bases{base::paths::home() + "/.icons", base::paths::dataHome() + "/icons"};
    for (const std::string& directory : base::paths::dataDirectories())
        bases.push_back(directory + "/icons");
    return bases;
}

static std::string trim(const std::string& text)
{
    const size_t start = text.find_first_not_of(" \t\r\n");
    const size_t end = text.find_last_not_of(" \t\r\n");
    return start == std::string::npos ? std::string() : text.substr(start, end - start + 1);
}

static std::vector<std::string> split(const std::string& text)
{
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, ',')) {
        part = trim(part);
        if (!part.empty())
            parts.push_back(part);
    }
    return parts;
}

IconLoader::GtkCache::GtkCache(const std::string& base)
{
    namespace fs = std::filesystem;
    const fs::path file = base + "/icon-theme.cache";
    std::error_code error;
    const auto cacheTime = fs::last_write_time(file, error);
    if (error || cacheTime < fs::last_write_time(base, error) || error)
        return;
    const std::optional<std::string> contents = base::file::read(file.string());
    if (contents)
        m_data.assign(contents->begin(), contents->end());
    if (m_data.empty() || read16(0) != 1)
        return;
    m_valid = true;
    // Stale when any directory it lists changed after it.
    const uint32_t list = read32(8);
    const uint32_t count = read32(list);
    for (uint32_t i = 0; i < count && m_valid; ++i) {
        const uint32_t offset = read32(list + 4 + 4 * i);
        if (!m_valid || offset >= m_data.size()) {
            m_valid = false;
            break;
        }
        const auto directoryTime =
            fs::last_write_time(base + "/" + reinterpret_cast<const char*>(m_data.data() + offset), error);
        if (error || cacheTime < directoryTime)
            m_valid = false;
    }
}

uint16_t IconLoader::GtkCache::read16(size_t offset)
{
    if (m_data.size() < 2 || offset > m_data.size() - 2 || (offset & 1)) {
        m_valid = false;
        return 0;
    }
    return uint16_t(m_data[offset + 1] | m_data[offset] << 8);
}

uint32_t IconLoader::GtkCache::read32(size_t offset)
{
    if (m_data.size() < 4 || offset > m_data.size() - 4 || (offset & 3)) {
        m_valid = false;
        return 0;
    }
    return uint32_t(m_data[offset + 3]) | uint32_t(m_data[offset + 2]) << 8 | uint32_t(m_data[offset + 1]) << 16
            | uint32_t(m_data[offset]) << 24;
}

std::vector<IconLoader::GtkCache::Image> IconLoader::GtkCache::lookup(const std::string& name)
{
    std::vector<Image> directories;
    if (!m_valid || name.empty())
        return directories;
    // GTK's icon_name_hash, on signed chars.
    uint32_t hash = uint32_t(static_cast<signed char>(name[0]));
    for (size_t i = 1; i < name.size(); ++i)
        hash = (hash << 5) - hash + uint32_t(static_cast<signed char>(name[i]));
    const uint32_t table = read32(4);
    const uint32_t buckets = read32(table);
    if (!m_valid || buckets == 0) {
        m_valid = false;
        return directories;
    }
    // A chain ends with 0xffffffff, which must not wrap round in 32 bits: a
    // miss then read past the end and took the whole cache for stale.
    for (uint32_t bucket = read32(table + 4 + (hash % buckets) * 4);
         bucket > 0 && size_t(bucket) + 12 <= m_data.size(); bucket = read32(bucket)) {
        const uint32_t nameOffset = read32(bucket + 4);
        if (nameOffset >= m_data.size() || name != reinterpret_cast<const char*>(m_data.data() + nameOffset))
            continue;
        const uint32_t list = read32(8);
        const uint32_t count = read32(list);
        const uint32_t images = read32(bucket + 8);
        const uint32_t length = read32(images);
        if (!m_valid || images + 4 + 8 * size_t(length) > m_data.size()) {
            m_valid = false;
            return {};
        }
        for (uint32_t j = 0; j < length && m_valid; ++j) {
            const uint32_t index = read16(images + 4 + 8 * j);
            // GTK's HAS_SUFFIX_SVG and HAS_SUFFIX_PNG.
            const uint16_t flags = read16(images + 4 + 8 * j + 2);
            const uint32_t offset = read32(list + 4 + index * 4);
            if (!m_valid || index >= count || offset >= m_data.size()) {
                m_valid = false;
                return {};
            }
            directories.push_back({reinterpret_cast<const char*>(m_data.data() + offset), (flags & 4) != 0,
                                   (flags & 2) != 0});
        }
        return directories;
    }
    return directories;
}

IconLoader::IconTheme& IconLoader::theme(const std::string& name)
{
    IconTheme& theme = m_themes[name];
    if (theme.loaded) {
        // Installing the first Flatpak application creates its icon directory.
        const bool appeared = std::any_of(theme.missing.begin(), theme.missing.end(), [](const std::string& root) {
            return std::filesystem::is_directory(root);
        });
        if (!appeared)
            return theme;
        theme = IconTheme();
        m_paths.clear();
    }
    theme.loaded = true;

    for (const std::string& base : iconBases()) {
        const std::string root = base + "/" + name;
        if (std::filesystem::is_directory(root)) {
            theme.bases.push_back(root);
            theme.caches.push_back(std::make_shared<GtkCache>(root));
        } else {
            theme.missing.push_back(root);
        }
    }
    std::ifstream index;
    for (const std::string& root : theme.bases) {
        index.open(root + "/index.theme");
        if (index.is_open())
            break;
    }
    if (!index.is_open())
        return theme;
    theme.found = true;

    // Sections of index.theme, keyed by group name.
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> groups;
    std::string group;
    std::string line;
    while (std::getline(index, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        if (line.front() == '[' && line.back() == ']') {
            group = line.substr(1, line.size() - 2);
            continue;
        }
        const size_t equals = line.find('=');
        if (equals != std::string::npos)
            groups[group][trim(line.substr(0, equals))] = trim(line.substr(equals + 1));
    }

    auto& main = groups["Icon Theme"];
    theme.parents = split(main["Inherits"]);
    std::vector<std::string> directories = split(main["Directories"]);
    for (const std::string& scaled : split(main["ScaledDirectories"]))
        directories.push_back(scaled);
    for (const std::string& path : directories) {
        auto& entry = groups[path];
        Directory directory;
        directory.path = path;
        directory.size = std::atoi(entry["Size"].c_str());
        directory.scale = std::max(1, std::atoi(entry["Scale"].c_str()));
        const std::string& type = entry["Type"];
        directory.type = type == "Fixed" ? 'F' : type == "Scalable" ? 'S' : 'T';
        directory.minimum = entry.count("MinSize") ? std::atoi(entry["MinSize"].c_str()) : directory.size;
        directory.maximum = entry.count("MaxSize") ? std::atoi(entry["MaxSize"].c_str()) : directory.size;
        if (entry.count("Threshold"))
            directory.threshold = std::atoi(entry["Threshold"].c_str());
        directory.generic = entry["Context"] != "Applications" && entry["Context"] != "MimeTypes";
        directory.applications = entry["Context"] == "Applications";
        theme.directories.push_back(directory);
    }
    return theme;
}

// directorySizeDistance in qiconloader.cpp, its Threshold quirk included.
static int sizeDistance(char type, int size, int minimum, int maximum, int threshold, int scale, int iconSize,
                        int iconScale)
{
    const int scaled = iconSize * iconScale;
    switch (type) {
    case 'F':
        return std::abs(size * scale - scaled);
    case 'S':
        if (scaled < minimum * scale)
            return minimum * scale - scaled;
        if (scaled > maximum * scale)
            return scaled - maximum * scale;
        return 0;
    default:
        if (scaled < (size - threshold) * scale)
            return minimum * scale - scaled;
        if (scaled > (size + threshold) * scale)
            return scaled - maximum * scale;
        return 0;
    }
}

// directoryMatchesSize in qiconloader.cpp.
static bool matchesSize(char type, int size, int minimum, int maximum, int threshold, int scale, int iconSize,
                        int iconScale)
{
    if (scale != iconScale)
        return false;
    switch (type) {
    case 'F':
        return size == iconSize;
    case 'S':
        return iconSize <= maximum && iconSize >= minimum;
    default:
        return iconSize >= size - threshold && iconSize <= size + threshold;
    }
}

// The theme lookup: the theme, its parents depth first, the first with the name
// giving every file it has of it, pictures before drawings; an exact size
// first, else the closest. Foreign is set for an application icon that only
// a parent or hicolor has. When a non-symbolic lookup at app sizes (>= 32)
// only hits a non-Applications context (e.g. Cutefish/devices/22/kdeconnect)
// in the current theme, prefer an Applications icon from a parent theme.
std::string IconLoader::lookup(const std::string& current, const std::string& name, const std::string& requested,
                               int size, int scale, bool* foreign, bool* isApp)
{
    struct Entry
    {
        const Directory* directory;
        std::string path;
    };
    const bool shortened = name.size() < requested.size();
    const bool preferApps = !shortened && !name.ends_with("-symbolic") && size >= 32;

    const auto pickBest = [&](const std::vector<Entry>& entries) -> const Entry* {
        const bool wantSymbolic = name.ends_with("-symbolic");
        const auto isSymbolic = [](const Entry& entry) {
            return entry.directory->path.find("symbolic") != std::string::npos;
        };
        for (int pass = 0; pass < 2; ++pass) {
            const bool allowSymbolic = wantSymbolic || pass == 1;
            for (const Entry& entry : entries) {
                if (!allowSymbolic && isSymbolic(entry))
                    continue;
                const Directory& d = *entry.directory;
                if (matchesSize(d.type, d.size, d.minimum, d.maximum, d.threshold, d.scale, size, scale))
                    return &entry;
            }
            const Entry* best = nullptr;
            int bestDistance = INT_MAX;
            for (const Entry& entry : entries) {
                if (!allowSymbolic && isSymbolic(entry))
                    continue;
                const Directory& d = *entry.directory;
                const int distance = sizeDistance(d.type, d.size, d.minimum, d.maximum, d.threshold, d.scale, size, scale);
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = &entry;
                }
            }
            if (best)
                return best;
        }
        return nullptr;
    };

    const auto collect = [&](const std::string& themeName, bool appsOnly) -> std::vector<Entry> {
        std::vector<Entry> entries;
        IconTheme& iconTheme = theme(themeName);
        for (size_t i = 0; i < iconTheme.bases.size(); ++i) {
            const std::string& root = iconTheme.bases[i];
            // The cache's directories for the name, in its order, and the
            // suffixes it records save the stats.
            GtkCache& cache = *iconTheme.caches[i];
            const std::vector<GtkCache::Image> cached = cache.lookup(name);
            if (cache.isValid()) {
                for (const GtkCache::Image& image : cached) {
                    const auto found = std::find_if(iconTheme.directories.begin(), iconTheme.directories.end(),
                                                    [&image](const Directory& d) { return d.path == image.directory; });
                    if (found == iconTheme.directories.end() || (shortened && !found->generic)
                        || (appsOnly && !found->applications))
                        continue;
                    const std::string base = root + "/" + found->path + "/" + name;
                    if (image.png)
                        entries.insert(entries.begin(), {&*found, base + ".png"});
                    else if (image.svg)
                        entries.push_back({&*found, base + ".svg"});
                }
                continue;
            }
            for (const Directory& directory : iconTheme.directories) {
                if ((shortened && !directory.generic) || (appsOnly && !directory.applications))
                    continue;
                const std::string base = root + "/" + directory.path + "/" + name;
                if (std::filesystem::exists(base + ".png"))
                    entries.insert(entries.begin(), {&directory, base + ".png"});
                else if (std::filesystem::exists(base + ".svg"))
                    entries.push_back({&directory, base + ".svg"});
            }
        }
        return entries;
    };

    std::string found;
    std::vector<Entry> entries;
    std::vector<std::string> visited;
    const auto search = [&](const auto& self, const std::string& themeName, bool appsOnly) -> void {
        if (themeName.empty() || std::find(visited.begin(), visited.end(), themeName) != visited.end())
            return;
        visited.push_back(themeName);
        std::vector<Entry> foundHere = collect(themeName, appsOnly);
        if (!foundHere.empty()) {
            found = themeName;
            entries = std::move(foundHere);
            return;
        }
        IconTheme& iconTheme = theme(themeName);
        std::vector<std::string> parents = iconTheme.parents;
        if (themeName != "hicolor" && std::find(parents.begin(), parents.end(), "hicolor") == parents.end())
            parents.push_back("hicolor");
        for (const std::string& parent : parents) {
            self(self, parent, appsOnly);
            if (!entries.empty())
                return;
        }
    };

    search(search, current, false);
    const Entry* best = pickBest(entries);

    // Avoid letting a small device/status glyph in the active theme mask a
    // proper Applications icon in an inherited theme (e.g. kdeconnect).
    if (best && preferApps && !best->directory->applications && found == current) {
        const std::string prevFound = std::move(found);
        std::vector<Entry> prevEntries = std::move(entries);
        found.clear();
        entries.clear();
        visited.clear();
        search(search, current, true);
        if (const Entry* appBest = pickBest(entries)) {
            best = appBest;
        } else {
            found = prevFound;
            entries = std::move(prevEntries);
            best = pickBest(entries);
        }
    }

    if (!best)
        return {};
    if (foreign)
        *foreign = found != current && best->directory->applications;
    if (isApp)
        *isApp = best->directory->applications;
    return best->path;
}

void IconLoader::reload()
{
    const std::lock_guard lock(lookupMutex);
    m_themes.clear();
    m_paths.clear();
    for (auto it = m_images.begin(); it != m_images.end();) {
        if (it->first.starts_with("theme:") || it->first.starts_with("pixmap:")) {
            m_index.erase(it->first);
            it = m_images.erase(it);
        } else {
            ++it;
        }
    }
}

std::string IconLoader::themeIconPath(const std::string& name, int size, double scale)
{
    return resolve(name, size, scale).path;
}

// The drawing with slots for a theme's file, which links to it share.
static std::string datedTemplate(const std::string& path)
{
    std::error_code error;
    const std::filesystem::path file = std::filesystem::canonical(path, error);
    if (error)
        return {};
    const std::filesystem::path directory = file.parent_path();
    const std::filesystem::path slots = directory.parent_path() / (directory.filename().string() + kDatedSuffix) / file.filename();
    return std::filesystem::is_regular_file(slots, error) ? slots.string() : std::string();
}

IconLoader::Resolved IconLoader::resolve(const std::string& name, int size, double scale)
{
    // A desktop entry's Icon may name a file by its absolute path.
    if (name.starts_with('/'))
        return {std::filesystem::is_regular_file(name) ? name : std::string(), {}, {}};

    const int iconScale = int(std::ceil(scale));
    const std::string current = Theme::currentIconTheme();
    const std::string key = name + "@" + std::to_string(size) + "x" + std::to_string(iconScale) + "/" + current;
    const std::lock_guard lock(lookupMutex);
    const auto it = m_paths.find(key);
    if (it != m_paths.end())
        return it->second;

    // A missing "a-b-c" falls back to "a-b", then "a"; then unthemed icons in
    // the icon base directories and /usr/share/pixmaps are checked.
    std::string path;
    bool foreign = false;
    bool isApp = false;
    for (std::string candidate = name; !candidate.empty();) {
        path = lookup(current, candidate, name, size, iconScale, &foreign, &isApp);
        if (!path.empty())
            break;
        const size_t dash = candidate.rfind('-');
        candidate = dash == std::string::npos ? std::string() : candidate.substr(0, dash);
    }
    if (path.empty()) {
        std::vector<std::string> fallbackDirs = iconBases();
        fallbackDirs.push_back("/usr/local/share/pixmaps");
        fallbackDirs.push_back("/usr/share/pixmaps");
        std::error_code error;
        for (const std::string& directory : fallbackDirs) {
            for (const char* extension : kExtensions) {
                const std::string candidate = directory + "/" + name + extension;
                if (std::filesystem::is_regular_file(candidate, error)) {
                    path = candidate;
                    foreign = true;
                    isApp = true;
                    break;
                }
            }
            if (!path.empty())
                break;
        }
    }
    Resolved resolved{path, {}, {}, false, false};
    const bool symbolic = name.ends_with("-symbolic");
    if (foreign && !symbolic) {
        resolved.plate = lookup(current, kPlateName, kPlateName, 64, 1, nullptr);
        resolved.appShape = true;
        resolved.normalize = true;
    } else if (!foreign) {
        resolved.dated = datedTemplate(path);
        resolved.appShape = isApp && !symbolic;
    }
    m_paths.emplace(key, resolved);
    return resolved;
}

} // namespace cutefish::ui
