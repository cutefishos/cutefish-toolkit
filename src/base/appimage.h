// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <optional>
#include <string>

#include "base/desktop_entry.h"

// Type 2 AppImages: self-contained ELF executables carrying a SquashFS image
// with a top-level .desktop file and icon.
namespace cutefish::base::appimage {

// The path absolute and without a trailing slash when its name ends in
// .AppImage (case-insensitive); empty otherwise. Reads nothing.
std::string appImagePath(const std::string& path);

// Whether path is a regular file carrying the Type 2 AppImage magic.
bool isAppImage(const std::string& path);

// The AppImage at path as an application that runs path directly, with its
// metadata from the top-level .desktop file and its icon cached under
// ~/.cache/cutefish/appimage. Falls back to the file's own name when the
// image holds no readable .desktop file. Nothing when path is not a regular
// ELF file ending in .AppImage.
std::optional<DesktopEntry> read(const std::string& path, const std::string& language = {});

} // namespace cutefish::base::appimage
