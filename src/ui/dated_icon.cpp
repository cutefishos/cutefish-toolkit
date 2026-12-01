// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/dated_icon.h"

#include <algorithm>
#include <memory>
#include <string>

#include <unicode/uchar.h>
#include <unicode/utf8.h>

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkTypeface.h"
#include "modules/skparagraph/include/Paragraph.h"
#include "modules/skparagraph/include/ParagraphBuilder.h"
#include "modules/skparagraph/include/ParagraphStyle.h"
#include "modules/skparagraph/include/TextStyle.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGRect.h"

#include "base/locale.h"
#include "ui/text_context.h"
#include "ui/text_lines.h"

namespace textlayout = skia::textlayout;

namespace cutefish::ui {

static constexpr int kWeekdayWeight = SkFontStyle::kMedium_Weight;
static constexpr int kDayWeight = SkFontStyle::kNormal_Weight;
// Thin strokes fade at the sizes the day stands alone at.
static constexpr int kDayAloneWeight = SkFontStyle::kMedium_Weight;
// For a font that does not tell its capitals' height.
static constexpr double kCapHeight = 0.72;
// The day's digits stand this much of the em apart, in place of the text
// font's tracking, which draws large sizes tight for running text.
static constexpr double kDayTracking = 0.04;
// Text of a script without capitals: its em by the slot's height, and its
// baseline below the slot's middle by the em, which centres ideographs.
static constexpr double kUncasedEm = 1.4;
static constexpr double kUncasedBaseline = 0.38;


// A slot of a dated drawing, taken out of it: a rectangle as tall as the
// text's capitals and as wide as the text may get, filled in the text's colour.
static std::optional<DateSlot> takeSlot(SkSVGDOM& svg, const char* id)
{
    sk_sp<SkSVGNode>* node = svg.findNodeById(id);
    if (!node || !*node || (*node)->tag() != SkSVGTag::kRect)
        return std::nullopt;
    const SkSVGRect& rect = static_cast<const SkSVGRect&>(**node);
    DateSlot slot;
    slot.rect = SkRect::MakeXYWH(rect.getX().value(), rect.getY().value(), rect.getWidth().value(),
                                 rect.getHeight().value());
    const auto& fill = rect.getFill();
    if (fill.isValue() && fill->type() == SkSVGPaint::Type::kColor && fill->color().type() == SkSVGColor::Type::kColor)
        slot.color = fill->color().color();
    (*node)->setAttribute("visibility", "hidden");
    return slot;
}

static UChar32 firstCodePoint(const std::string& text)
{
    int32_t offset = 0;
    UChar32 first = 0;
    if (!text.empty())
        U8_NEXT(text.data(), offset, int32_t(text.size()), first);
    return first;
}

// The weekday as a calendar heads a day with it: the language's abbreviation
// on its own, without the full stop some end it with, its first letter a
// capital.
static std::string weekdayText(const base::CalendarDate& date)
{
    std::string text = base::Locale::system().standaloneDayName(date.dayOfWeek(), base::Locale::FormatType::Short);
    if (text.ends_with('.'))
        text.pop_back();
    const UChar32 first = firstCodePoint(text);
    if (first > 0 && u_islower(first)) {
        char capital[U8_MAX_LENGTH];
        int32_t length = 0;
        U8_APPEND_UNSAFE(capital, length, u_toupper(first));
        text.replace(0, size_t(U8_LENGTH(first)), capital, size_t(length));
    }
    return text;
}

// Calendars of this region print the days off in red, where a red weekday
// would read as one: there it takes the day's colour.
static bool weekdayTakesDayColor()
{
    return base::Locale::system().territory() == "JP";
}

static std::unique_ptr<textlayout::Paragraph> slotParagraph(const TextContext& context, const std::string& text,
                                                            double em, int weight, SkColor color,
                                                            std::optional<double> tracking)
{
    textlayout::TextStyle style = context.style(em, weight, Color::fromArgb(color));
    // The same drawing at every size: the exact size instead of the whole
    // pixels text in windows takes, unhinted, greyscale.
    style.setFontSize(SkScalar(em));
    if (tracking)
        style.setLetterSpacing(SkScalar(em * *tracking));
    style.setFontEdging(SkFont::Edging::kAntiAlias);
    style.setFontHinting(SkFontHinting::kNone);
    style.setSubpixel(true);
    textlayout::ParagraphStyle paragraphStyle;
    paragraphStyle.setTextStyle(style);
    auto builder = textlayout::ParagraphBuilder::make(paragraphStyle, context.fontCollection(), context.unicode());
    builder->pushStyle(style);
    builder->addText(text.data(), text.size());
    builder->pop();
    std::unique_ptr<textlayout::Paragraph> paragraph = builder->Build();
    paragraph->layout(SK_ScalarInfinity);
    return paragraph;
}

// Text in a slot, in device pixels. Capitals and digits are as tall as the
// slot and stand on its bottom edge, on a whole pixel row; a script without
// capitals is centred on the slot. The glyphs are centred across the slot,
// and drawn smaller when they are wider than it. A tracking, in em, replaces
// the text font's own.
static void drawSlotText(SkCanvas* canvas, const TextContext& context, const SkRect& slot, const std::string& text,
                         int weight, SkColor color, std::optional<double> tracking = std::nullopt)
{
    const UChar32 first = firstCodePoint(text);
    const bool capitals = u_isupper(first) || u_isdigit(first);
    double capHeight = kCapHeight;
    if (const sk_sp<SkTypeface> typeface = context.typeface(weight)) {
        SkFontMetrics metrics;
        SkFont(typeface, 1).getMetrics(&metrics);
        if (metrics.fCapHeight > 0)
            capHeight = metrics.fCapHeight;
    }
    double em = capitals ? slot.height() / capHeight : slot.height() * kUncasedEm;
    std::unique_ptr<textlayout::Paragraph> paragraph = slotParagraph(context, text, em, weight, color, tracking);
    RectF ink = inkBoundingRect(paragraph.get(), em, 1, false);
    if (ink.width > slot.width()) {
        em *= slot.width() / ink.width;
        paragraph = slotParagraph(context, text, em, weight, color, tracking);
        ink = inkBoundingRect(paragraph.get(), em, 1, false);
    }
    if (ink.width <= 0)
        return;
    const double baseline = std::round(slot.centerY() + em * (capitals ? capHeight / 2 : kUncasedBaseline));
    paragraph->paint(canvas, SkScalar(slot.centerX() - (ink.x + ink.width / 2)),
                     SkScalar(baseline - paragraph->getAlphabeticBaseline()));
}

std::optional<DateSlots> takeDateSlots(SkSVGDOM& svg)
{
    const std::optional<DateSlot> weekday = takeSlot(svg, "weekday");
    const std::optional<DateSlot> day = takeSlot(svg, "day");
    const std::optional<DateSlot> dayAlone = takeSlot(svg, "day-alone");
    if (!weekday || !day)
        return std::nullopt;
    return DateSlots {*weekday, *day, dayAlone};
}

void drawDate(SkCanvas* canvas, const TextContext& context, const DateSlots& slots, const SkMatrix& fit, bool alone,
              const base::CalendarDate& date)
{
    const std::string dayText = std::to_string(date.day);
    if (alone && slots.dayAlone) {
        drawSlotText(canvas, context, fit.mapRect(slots.dayAlone->rect), dayText, kDayAloneWeight,
                     slots.dayAlone->color, kDayTracking);
    } else {
        drawSlotText(canvas, context, fit.mapRect(slots.weekday.rect), weekdayText(date), kWeekdayWeight,
                     weekdayTakesDayColor() ? slots.day.color : slots.weekday.color);
        drawSlotText(canvas, context, fit.mapRect(slots.day.rect), dayText, kDayWeight, slots.day.color,
                     kDayTracking);
    }
}

} // namespace cutefish::ui
