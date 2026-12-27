// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cutefish::base {
class EventLoop;
namespace dbus {
class Slot;
}
}

namespace cutefish::ui::wayland {

// The types a sandboxed target asks for in place of "text/uri-list", whose
// paths it cannot open. The data is a key it trades for the files at
// org.freedesktop.portal.FileTransfer. Some targets know the second name only.
extern const char* const kFileTransferMimeTypes[2];
bool isFileTransferType(std::string_view mimeType);

// The files of a "text/uri-list" that can go through the portal: all of
// them, or none when one is not a local file or there is no portal.
std::vector<std::string> transferableFiles(base::EventLoop& loop, const std::string& uriList);

// Registers files with the portal and writes the keys to the targets.
class FileTransfers
{
public:
    explicit FileTransfers(base::EventLoop& loop);
    // Closes the descriptors of the transfers still running.
    ~FileTransfers();

    FileTransfers(const FileTransfers&) = delete;
    FileTransfers& operator=(const FileTransfers&) = delete;

    // Takes the descriptor; it is closed with nothing written on failure.
    void send(const std::vector<std::string>& paths, int fd);

private:
    struct Transfer;

    void addFiles(uint64_t id);
    void keep(uint64_t id, base::dbus::Slot call);
    void finish(uint64_t id, bool succeeded);

    base::EventLoop& m_loop;
    std::map<uint64_t, std::unique_ptr<Transfer>> m_transfers;
    uint64_t m_nextId = 0;
};

} // namespace cutefish::ui::wayland
