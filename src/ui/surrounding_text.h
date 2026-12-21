// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <algorithm>
#include <string>

#include "ui/event.h"

namespace cutefish::ui {

inline void setSurroundingText(TextInputState& state, const std::string& text, size_t cursor, size_t anchor)
{
    // text-input-v3 allows 4000 UTF-8 bytes including the entire selection.
    constexpr size_t limit = 4000;
    const auto [first, last] = std::minmax(cursor, anchor);
    if (last > text.size() || last - first > limit) {
        state.surroundingText.clear();
        state.cursor = state.anchor = 0;
        return;
    }

    size_t start = 0;
    size_t end = text.size();
    if (end > limit) {
        const size_t padding = (limit - (last - first)) / 2;
        start = first > padding ? first - padding : 0;
        start = std::min(start, text.size() - limit);
        end = start + limit;
        while (start < first && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80)
            ++start;
        while (end > last && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
            --end;
    }
    state.surroundingText.assign(text, start, end - start);
    state.cursor = cursor - start;
    state.anchor = anchor - start;
}

} // namespace cutefish::ui
