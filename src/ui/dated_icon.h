// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <optional>

#include "include/core/SkColor.h"
#include "include/core/SkRect.h"

class SkCanvas;
class SkMatrix;
class SkSVGDOM;

namespace cutefish::base {
struct CalendarDate;
}

namespace cutefish::ui {

class TextContext;

struct DateSlot
{
    SkRect rect;
    SkColor color = SK_ColorBLACK;
};

// The slots of a dated drawing, in its view box: where the weekday and the
// day go over each other, and where the day stands alone, if it has one.
struct DateSlots
{
    DateSlot weekday;
    DateSlot day;
    std::optional<DateSlot> dayAlone;
};

// Takes the slots out of a dated drawing, so it renders without them; empty
// when it lacks the weekday's or the day's.
std::optional<DateSlots> takeDateSlots(SkSVGDOM& svg);

// The date in the slots, mapped by fit onto the canvas: the weekday over the
// day, or, when alone and the drawing has a slot for it, the day alone.
void drawDate(SkCanvas* canvas, const TextContext& context, const DateSlots& slots, const SkMatrix& fit, bool alone,
              const base::CalendarDate& date);

} // namespace cutefish::ui
