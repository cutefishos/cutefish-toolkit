// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/painter.h"
#include "ui/outer_shadow_private.h"
#include "ui/path_private.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <utility>

#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkM44.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkRuntimeEffect.h"
#include "include/core/SkRegion.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"

#include "ui/icon_loader.h"
#include "ui/image.h"
#include "ui/smooth_rectangle.h"
#include "ui/rounded_path.h"
#include "ui/rounded_shape.h"
#include "ui/theme.h"

namespace cutefish::ui {

static SkRect toSkRect(const Rect& rect)
{
    return SkRect::MakeXYWH(rect.x, rect.y, rect.width, rect.height);
}

static SkPaint makePaint(Color color, double opacity, bool antialias)
{
    SkPaint paint;
    paint.setColor(color.withAlpha(color.a / 255.0 * opacity).argb());
    paint.setAntiAlias(antialias);
    return paint;
}

Painter::Painter(SkCanvas* canvas, double scale)
    : m_canvas(canvas)
    , m_scale(scale)
{
}

void Painter::save()
{
    m_saved.push_back({m_offset, m_opacity});
    m_canvas->save();
}

void Painter::restore()
{
    m_offset = m_saved.back().offset;
    m_opacity = m_saved.back().opacity;
    m_saved.pop_back();
    m_canvas->restore();
}

void Painter::clip(const RectF& rect)
{
    m_canvas->clipRect(toSkRect(deviceRect(rect)));
}

// The clip in the painter's device pixels, before the canvas's own matrix
// (a layer's texture offset).
static SkIRect untransformedClip(SkCanvas* canvas)
{
    SkMatrix inverse;
    const SkIRect device = canvas->getDeviceClipBounds();
    if (!canvas->getTotalMatrix().invert(&inverse))
        return device;
    return inverse.mapRect(SkRect::Make(device)).roundOut();
}

RectF Painter::clipBounds() const
{
    const SkIRect device = untransformedClip(m_canvas);
    return {device.left() / m_scale - m_offset.x, device.top() / m_scale - m_offset.y, device.width() / m_scale,
            device.height() / m_scale};
}

std::vector<RectF> Painter::clipRects() const
{
    if (!m_damage)
        return {clipBounds()};
    SkRegion parts(*m_damage);
    parts.op(untransformedClip(m_canvas), SkRegion::kIntersect_Op);
    // A region keeps its rects in horizontal bands, cutting a column at every
    // band another part starts or ends; the columns are joined again.
    std::vector<SkIRect> columns;
    for (SkRegion::Iterator it(parts); !it.done(); it.next()) {
        const SkIRect& rect = it.rect();
        const auto above = std::find_if(columns.begin(), columns.end(), [&rect](const SkIRect& column) {
            return column.left() == rect.left() && column.right() == rect.right() && column.bottom() == rect.top();
        });
        if (above != columns.end())
            above->fBottom = rect.bottom();
        else
            columns.push_back(rect);
    }
    std::vector<RectF> rects;
    for (const SkIRect& device : columns) {
        rects.push_back({device.left() / m_scale - m_offset.x, device.top() / m_scale - m_offset.y,
                         device.width() / m_scale, device.height() / m_scale});
    }
    return rects;
}

void Painter::clipRoundedRect(const RectF& rect, double radius, Corners corners)
{
    const SkRect device = toSkRect(snappedRect(rect));
    const SkScalar r = SkScalar(radius * m_scale);
    if (corners == Corners::Continuous)
        m_canvas->clipPath(roundedRectPath(device, r, true), true);
    else
        m_canvas->clipRRect(SkRRect::MakeRectXY(device, r, r), true);
}

void Painter::clipOutRoundedRect(const RectF& rect, double radius, Corners corners)
{
    const SkRect device = toSkRect(snappedRect(rect));
    const SkScalar r = SkScalar(radius * m_scale);
    if (corners == Corners::Continuous)
        m_canvas->clipPath(roundedRectPath(device, r, true), SkClipOp::kDifference, true);
    else
        m_canvas->clipRRect(SkRRect::MakeRectXY(device, r, r), SkClipOp::kDifference, true);
}

void Painter::translate(PointF offset)
{
    m_offset.x += offset.x;
    m_offset.y += offset.y;
}

void Painter::rotate(double degrees, PointF centre)
{
    m_canvas->rotate(SkScalar(degrees), SkScalar((m_offset.x + centre.x) * m_scale),
                     SkScalar((m_offset.y + centre.y) * m_scale));
}

// Where a GPU rasterises a plain rectangle: a pixel is covered when
// its centre is, so an edge on a pixel centre goes to the lower side.
int Painter::toDevice(double logical) const
{
    return int(std::ceil(logical * m_scale - 0.5));
}

Rect Painter::deviceRect(const RectF& rect) const
{
    const int left = toDevice(m_offset.x + rect.x);
    const int top = toDevice(m_offset.y + rect.y);
    const int right = toDevice(m_offset.x + rect.right());
    const int bottom = toDevice(m_offset.y + rect.bottom());
    return {left, top, right - left, bottom - top};
}

int Painter::borderWidth(double logical) const
{
    return std::max(1, int(std::lround(logical * m_scale)));
}

void Painter::fillRect(const RectF& rect, Color color)
{
    m_canvas->drawRect(toSkRect(deviceRect(rect)), makePaint(color, m_opacity, false));
}

Corners themeCorners()
{
    return Theme::current().continuousCorners ? Corners::Continuous : Corners::Circular;
}

Rect Painter::snappedRect(const RectF& rect) const
{
    constexpr double kSlack = 1e-4;
    const auto snapped = [this](double begin, double extent) {
        return std::pair{int(std::ceil(begin * m_scale - kSlack)),
                         std::max(int(std::floor(extent * m_scale + kSlack)), 1)};
    };
    const auto [x, width] = snapped(m_offset.x + rect.x, rect.width);
    const auto [y, height] = snapped(m_offset.y + rect.y, rect.height);
    return {x, y, width, height};
}

static SkColor4f premultiplied(Color color, double opacity)
{
    const float a = float(color.a / 255.0 * opacity);
    return {float(color.r / 255.0) * a, float(color.g / 255.0) * a, float(color.b / 255.0) * a, a};
}

void Painter::drawRoundedRect(const RectF& rect, const RoundedShape& shape, Color fill, double borderWidth,
                              Color border)
{
    const bool paintsFill = fill.a > 0;
    const bool paintsBorder = borderWidth > 0 && border.a > 0;
    if (rect.width <= 0 || rect.height <= 0 || (!paintsFill && !paintsBorder))
        return;

    // The shape snaps, so a ring around a field lands where the field does;
    // the inset and the border are whole pixels.
    const double inset = std::round(shape.inset * m_scale);
    const double borderPixels = borderWidth > 0 ? std::max(std::round(borderWidth * m_scale), 1.0) : 0;
    const Rect snapped = snappedRect({rect.x - shape.inset, rect.y - shape.inset, rect.width + 2 * shape.inset,
                                      rect.height + 2 * shape.inset});
    const SkIRect quad = SkIRect::MakeXYWH(snapped.x, snapped.y, snapped.width, snapped.height)
                                 .makeInset(int(inset), int(inset));
    drawRoundedShape(m_canvas, {quad, float(std::max(shape.radius, 0.0) * m_scale), float(inset), float(borderPixels),
                                shape.corners == Corners::Continuous, premultiplied(fill, m_opacity),
                                premultiplied(paintsBorder ? border : Color{0, 0, 0, 0}, m_opacity)});
}

void Painter::fillRoundedRect(const RectF& rect, double radius, Color color, Corners corners)
{
    drawRoundedRect(rect, {radius, 0, corners}, color);
}

void Painter::fillDeviceRoundedRect(const Rect& rect, double radiusPx, Color color)
{
    const SkScalar r = SkScalar(radiusPx);
    m_canvas->drawRRect(SkRRect::MakeRectXY(toSkRect(rect), r, r), makePaint(color, m_opacity, true));
}

void Painter::strokeDeviceRoundedRect(const Rect& rect, double radiusPx, Color color, double widthPx)
{
    SkPaint paint = makePaint(color, m_opacity, true);
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(SkScalar(widthPx));
    const SkScalar half = SkScalar(widthPx / 2);
    const SkScalar r = std::max(SkScalar(radiusPx) - half, SkScalar(0));
    m_canvas->drawRRect(SkRRect::MakeRectXY(toSkRect(rect).makeInset(half, half), r, r), paint);
}

void Painter::strokeRoundedRect(const RectF& rect, double radius, Color color, int widthPx, Corners corners)
{
    drawRoundedRect(rect, {radius, 0, corners}, Color{0, 0, 0, 0}, widthPx / m_scale, color);
}

void Painter::strokeCornerRadiiRect(const RectF& rect, const CornerRadii& radii, Color color,
                                    double widthPx)
{
    if (rect.width <= 0 || rect.height <= 0 || color.a == 0 || widthPx <= 0)
        return;
    // A border of whole device pixels, drawn inside the outline: the shape is
    // inset by half the border, and each radius follows.
    const double width = borderWidth(widthPx);
    const double half = width / 2;
    const SkVector corners[4] = {
        SkVector::Make(SkScalar(std::max(radii.topLeft * m_scale - half, 0.0)),
                       SkScalar(std::max(radii.topLeft * m_scale - half, 0.0))),
        SkVector::Make(SkScalar(std::max(radii.topRight * m_scale - half, 0.0)),
                       SkScalar(std::max(radii.topRight * m_scale - half, 0.0))),
        SkVector::Make(SkScalar(std::max(radii.bottomRight * m_scale - half, 0.0)),
                       SkScalar(std::max(radii.bottomRight * m_scale - half, 0.0))),
        SkVector::Make(SkScalar(std::max(radii.bottomLeft * m_scale - half, 0.0)),
                       SkScalar(std::max(radii.bottomLeft * m_scale - half, 0.0))),
    };
    SkRRect rrect;
    const SkRect bounds = SkRect::MakeXYWH(SkScalar(rect.x * m_scale), SkScalar(rect.y * m_scale),
                                           SkScalar(rect.width * m_scale),
                                           SkScalar(rect.height * m_scale));
    rrect.setRectRadii(bounds.makeInset(SkScalar(half), SkScalar(half)), corners);
    SkPaint paint = makePaint(color, m_opacity, true);
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(SkScalar(width));
    m_canvas->drawRRect(rrect, paint);
}

static sk_sp<SkShader> makeShader(const LinearGradient& gradient, PointF offset, double scale, double opacity)
{
    std::vector<SkColor4f> colors;
    std::vector<float> positions;
    for (const GradientStop& stop : gradient.stops) {
        SkColor4f color = SkColor4f::FromColor(stop.color.argb());
        color.fA *= float(opacity);
        colors.push_back(color);
        positions.push_back(float(stop.position));
    }
    const SkPoint points[2] = {
        {SkScalar((offset.x + gradient.start.x) * scale), SkScalar((offset.y + gradient.start.y) * scale)},
        {SkScalar((offset.x + gradient.end.x) * scale), SkScalar((offset.y + gradient.end.y) * scale)},
    };
    const SkGradient::Colors spec(SkSpan<const SkColor4f>(colors), SkSpan<const float>(positions), SkTileMode::kClamp);
    return SkShaders::LinearGradient(points, SkGradient(spec, SkGradient::Interpolation()));
}

// The fade of an EdgeFade, per pixel: the same arithmetic as the compositor's
// glass shaders, so the content and the glass under it fade together. `color` is
// premultiplied.
static sk_sp<SkShader> edgeFadeShader(const EdgeFade& fade, const SkV4& color)
{
    static const sk_sp<SkRuntimeEffect> effect = [] {
        SkRuntimeEffect::Result result = SkRuntimeEffect::MakeForShader(SkString(R"(
            uniform float4 lines;   // top line, bottom line, top length, bottom length
            uniform float3 shape;   // left, right, bottom corner radius
            uniform float4 color;

            float ramp(float t) {
                t = clamp(t, 0.0, 1.0);
                return t * t;
            }

            // How far p is inside the shape's bottom boundary: the bottom line between
            // its corners and the two quarter arcs.
            float bottomDistance(float2 p) {
                float bottom = lines.y;
                if (p.y >= bottom)
                    return 0.0;
                float r = shape.z;
                if (r <= 0.0)
                    return bottom - p.y;
                float dx = max(max(shape.x + r - p.x, p.x - (shape.y - r)), 0.0);
                float d = length(float2(dx, bottom - p.y));
                float2 cl = float2(shape.x + r, bottom - r);
                float2 cr = float2(shape.y - r, bottom - r);
                if (p.x < cl.x) {
                    float2 v = p - cl;
                    float da = v.y < 0.0 ? length(p - float2(shape.x, cl.y)) : max(r - length(v), 0.0);
                    d = min(d, da);
                } else if (p.x > cr.x) {
                    float2 v = p - cr;
                    float da = v.y < 0.0 ? length(p - float2(shape.y, cr.y)) : max(r - length(v), 0.0);
                    d = min(d, da);
                }
                return d;
            }

            half4 main(float2 p) {
                float a = 1.0;
                if (lines.z > 0.0)
                    a *= ramp((p.y - lines.x) / lines.z);
                if (lines.w > 0.0)
                    a *= ramp(bottomDistance(p) / lines.w);
                return half4(color * a);
            }
        )"));
        if (!result.effect)
            fprintf(stderr, "cutefish-toolkit: %s\n", result.errorText.c_str());
        return result.effect;
    }();
    if (!effect)
        return nullptr;
    SkRuntimeShaderBuilder builder(effect);
    builder.uniform("lines") = SkV4{float(fade.top), float(fade.bottom), float(fade.topLength), float(fade.bottomLength)};
    builder.uniform("shape") = SkV3{float(fade.left), float(fade.right), float(fade.cornerRadius)};
    builder.uniform("color") = color;
    return builder.makeShader();
}

void fadeEdges(SkCanvas* canvas, const SkRect& rect, const EdgeFade& fade)
{
    if (rect.isEmpty() || (fade.topLength <= 0 && fade.bottomLength <= 0))
        return;
    SkPaint paint;
    paint.setShader(edgeFadeShader(fade, SkV4{0, 0, 0, 1}));
    paint.setBlendMode(SkBlendMode::kDstIn);
    // The fade is below one only within the top length of the top line, and within
    // the bottom length plus the corner radius of the bottom line (the arcs and the
    // distance to their ends are all inside that): the rest is left as it is, so
    // the shader runs over two strips and not the whole layer. A pixel is multiplied
    // once, so the strips never overlap.
    const float topTo = fade.topLength > 0 ? std::min(rect.bottom(), float(fade.top + fade.topLength)) : rect.top();
    const float bottomFrom = fade.bottomLength > 0
            ? std::max(rect.top(), float(fade.bottom - fade.cornerRadius - fade.bottomLength) - 1.0f)
            : rect.bottom();
    if (bottomFrom <= topTo) {
        canvas->drawRect(rect, paint);
        return;
    }
    if (topTo > rect.top())
        canvas->drawRect(SkRect::MakeLTRB(rect.left(), rect.top(), rect.right(), topTo), paint);
    if (bottomFrom < rect.bottom())
        canvas->drawRect(SkRect::MakeLTRB(rect.left(), bottomFrom, rect.right(), rect.bottom()), paint);
}

void Painter::fillRoundedRect(const RectF& rect, double radius, Color color, const EdgeFade& fade, Corners corners)
{
    const SkRect device = toSkRect(snappedRect(rect));
    const SkScalar r = SkScalar(radius * m_scale);
    EdgeFade inDevice;
    inDevice.top = (m_offset.y + fade.top) * m_scale;
    inDevice.bottom = (m_offset.y + fade.bottom) * m_scale;
    inDevice.topLength = fade.topLength * m_scale;
    inDevice.bottomLength = fade.bottomLength * m_scale;
    inDevice.left = (m_offset.x + fade.left) * m_scale;
    inDevice.right = (m_offset.x + fade.right) * m_scale;
    inDevice.cornerRadius = fade.cornerRadius * m_scale;
    // The paint's own colour only carries the opacity; the shader has the colour.
    const SkColor4f own = makePaint(color, m_opacity, true).getColor4f();
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setShader(edgeFadeShader(inDevice, SkV4{own.fR * own.fA, own.fG * own.fA, own.fB * own.fA, own.fA}));
    if (corners == Corners::Continuous)
        m_canvas->drawPath(roundedRectPath(device, r, true), paint);
    else
        m_canvas->drawRRect(SkRRect::MakeRectXY(device, r, r), paint);
}

void Painter::fillRoundedRect(const RectF& rect, double radius, const LinearGradient& gradient, Corners corners)
{
    if (gradient.stops.empty())
        return;
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setShader(makeShader(gradient, m_offset, m_scale, m_opacity));
    const SkRect device = toSkRect(snappedRect(rect));
    const SkScalar r = SkScalar(radius * m_scale);
    if (corners == Corners::Continuous)
        m_canvas->drawPath(roundedRectPath(device, r, true), paint);
    else
        m_canvas->drawRRect(SkRRect::MakeRectXY(device, r, r), paint);
}

SkPath Painter::toSkPath(const Path& path) const
{
    return PathAccess::toSkPath(path, m_scale, m_offset);
}

void Painter::fillPath(const Path& path, Color color)
{
    m_canvas->drawPath(toSkPath(path), makePaint(color, m_opacity, true));
}

void Painter::fillPath(const Path& path, const LinearGradient& gradient)
{
    if (gradient.stops.empty())
        return;
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setShader(makeShader(gradient, m_offset, m_scale, m_opacity));
    m_canvas->drawPath(toSkPath(path), paint);
}

void Painter::strokePath(const Path& path, Color color, double width, LineCap cap, LineJoin join)
{
    SkPaint paint = makePaint(color, m_opacity, true);
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(SkScalar(width * m_scale));
    switch (cap) {
    case LineCap::Butt:
        paint.setStrokeCap(SkPaint::kButt_Cap);
        break;
    case LineCap::Round:
        paint.setStrokeCap(SkPaint::kRound_Cap);
        break;
    case LineCap::Square:
        paint.setStrokeCap(SkPaint::kSquare_Cap);
        break;
    }
    switch (join) {
    case LineJoin::Miter:
        paint.setStrokeJoin(SkPaint::kMiter_Join);
        break;
    case LineJoin::Round:
        paint.setStrokeJoin(SkPaint::kRound_Join);
        break;
    case LineJoin::Bevel:
        paint.setStrokeJoin(SkPaint::kBevel_Join);
        break;
    }
    m_canvas->drawPath(toSkPath(path), paint);
}

void Painter::drawSvg(const std::string& file, const RectF& rect, std::optional<Color> tint)
{
    const Rect device = deviceRect(rect);
    if (device.width <= 0 || device.height <= 0)
        return;
    const sk_sp<SkImage> image = IconLoader::instance().svg(file, device.width, device.height, tint ? &*tint : nullptr);
    drawImage(image.get(), device.x, device.y);
}

void Painter::drawSmoothRectangle(const RectF& rect, double radius, Color fill, double borderWidth, Color border)
{
    if (rect.width <= 0 || rect.height <= 0)
        return;
    // A radius of half a pixel or less draws square corners.
    if (std::min(std::min(rect.width, rect.height) * 0.4999, radius) > 0.5) {
        drawSmoothRoundedRectangle(m_canvas, {m_offset.x + rect.x, m_offset.y + rect.y, rect.width, rect.height},
                                  radius, m_scale, fill, border.a > 0 ? borderWidth : 0, border, float(m_opacity));
        return;
    }
    const SkRect device = SkRect::MakeXYWH(SkScalar((m_offset.x + rect.x) * m_scale), SkScalar((m_offset.y + rect.y) * m_scale),
                                           SkScalar(rect.width * m_scale), SkScalar(rect.height * m_scale));
    const SkScalar r = SkScalar(std::clamp(radius, 0.0, std::min(rect.width, rect.height) / 2) * m_scale);
    const SkRRect outer = SkRRect::MakeRectXY(device, r, r);
    const SkScalar width = SkScalar(std::max(borderWidth, 0.0) * m_scale);
    if (width <= 0 || border.a == 0) {
        m_canvas->drawRRect(outer, makePaint(fill, m_opacity, true));
        return;
    }
    const SkScalar innerRadius = std::max<SkScalar>(0, r - width);
    const SkRRect inner = SkRRect::MakeRectXY(device.makeInset(width, width), innerRadius, innerRadius);
    if (fill.a > 0)
        m_canvas->drawRRect(inner, makePaint(fill, m_opacity, true));
    m_canvas->drawDRRect(outer, inner, makePaint(border, m_opacity, true));
}

void Painter::fillEllipse(const RectF& rect, Color color)
{
    m_canvas->drawOval(toSkRect(deviceRect(rect)), makePaint(color, m_opacity, true));
}

void Painter::drawShadow(const RectF& rect, double radius, double sigma, Color color,
                         PointF offset)
{
    SkPaint paint = makePaint(color, m_opacity, true);
    paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, SkScalar(sigma * m_scale)));
    const RectF shifted = {rect.x + offset.x, rect.y + offset.y, rect.width, rect.height};
    const SkScalar r = SkScalar(radius * m_scale);
    m_canvas->drawRRect(SkRRect::MakeRectXY(toSkRect(deviceRect(shifted)), r, r), paint);
}

static void paintOuterShadow(SkCanvas* canvas, const SkRect& shape, SkScalar radius, bool continuous,
                             SkScalar sigma, SkVector offset, const SkPaint& base)
{
    SkPaint paint = base;
    paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, sigma));
    canvas->save();
    canvas->clipPath(roundedRectPath(shape, radius, continuous), SkClipOp::kDifference, true);
    canvas->drawPath(roundedRectPath(shape.makeOffset(offset), radius, continuous), paint);
    canvas->restore();
}

// Outer shadows drawn lately, as white coverage in device pixels. An axis
// long enough to hold a run of pixels clear of the corners and their blur
// is kept at that short length and stretched there; a shorter one is kept
// at its own length.
static constexpr size_t kShadowMasksBytes = size_t(16) * 1024 * 1024;
// Shadows of every kind the shell draws are in use together (cards, peeks, tiles,
// panels, menus, the dock), each a few tens of kilobytes; more entries than that
// would make a cycle through them miss every time.
static constexpr size_t kShadowMasks = 96;

namespace {

struct ShadowMaskKey
{
    const void* context = nullptr;
    int radius = 0;
    int sigma = 0;
    int offsetX = 0;
    int offsetY = 0;
    bool continuous = false;
    // A second layer, and the opacities of both, when two black shadows are one
    // mask (alpha is 0 for a mask of white coverage that the colour tints).
    int sigma2 = 0;
    int offset2X = 0;
    int offset2Y = 0;
    int alpha = 0;
    int alpha2 = 0;
    // 0 for an axis that stretches.
    int width = 0;
    int height = 0;

    bool operator==(const ShadowMaskKey&) const = default;
};

struct ShadowMask
{
    ShadowMaskKey key;
    sk_sp<SkImage> image;
    // Device pixels from the image's edge to the shape's.
    int margin = 0;
    // From the shape's edge to its stretched pixel, on an axis that stretches.
    int stretchX = 0;
    int stretchY = 0;
};

} // namespace

static int sixtyFourths(double value)
{
    return int(std::lround(value * 64));
}

// Device pixels from the shape's edge to a pixel clear of the corners and the blur.
static int shadowMaskInner(const ShadowMaskKey& key)
{
    const double reach = std::ceil(3 * std::max(key.sigma, key.sigma2) / 64.0);
    const double shift = std::ceil(std::max({std::abs(key.offsetX), std::abs(key.offsetY),
                                             std::abs(key.offset2X), std::abs(key.offset2Y)})
                                   / 64.0);
    return int(std::ceil(key.radius / 64.0 * (key.continuous ? 1.5 : 1.0)) + reach + shift) + 1;
}

static const ShadowMask* shadowMask(SkCanvas* canvas, const ShadowMaskKey& key)
{
    thread_local std::list<ShadowMask> masks;
    for (auto it = masks.begin(); it != masks.end(); ++it) {
        if (it->key == key && !it->image->isValid(canvas->baseRecorder())) {
            masks.erase(it);
            break;
        }
        if (it->key == key) {
            masks.splice(masks.begin(), masks, it);
            return &masks.front();
        }
    }

    const double radius = key.radius / 64.0;
    const double sigma = key.sigma / 64.0;
    const SkVector offset = {SkScalar(key.offsetX / 64.0), SkScalar(key.offsetY / 64.0)};
    const SkVector offset2 = {SkScalar(key.offset2X / 64.0), SkScalar(key.offset2Y / 64.0)};
    const double sigma2 = key.sigma2 / 64.0;
    const double reach = std::ceil(3 * std::max(sigma, sigma2));
    const double shift = std::ceil(std::max({std::abs(offset.x()), std::abs(offset.y()),
                                             std::abs(offset2.x()), std::abs(offset2.y())}));
    const int inner = shadowMaskInner(key);
    ShadowMask mask;
    mask.key = key;
    mask.margin = int(reach + shift) + 1;
    mask.stretchX = key.width ? 0 : inner;
    mask.stretchY = key.height ? 0 : inner;
    const int width = key.width ? key.width : 2 * inner + 1;
    const int height = key.height ? key.height : 2 * inner + 1;

    const SkImageInfo info = SkImageInfo::MakeN32Premul(width + 2 * mask.margin, height + 2 * mask.margin);
    const sk_sp<SkSurface> surface = canvas->makeSurface(info);
    if (!surface)
        return nullptr;
    SkCanvas* target = surface->getCanvas();
    target->clear(SK_ColorTRANSPARENT);
    SkPaint paint;
    paint.setColor(key.alpha > 0 ? SkColorSetARGB(uint8_t(key.alpha), 0, 0, 0) : SK_ColorWHITE);
    paint.setAntiAlias(true);
    const SkRect shape = SkRect::MakeXYWH(SkScalar(mask.margin), SkScalar(mask.margin), SkScalar(width),
                                          SkScalar(height));
    paintOuterShadow(target, shape, SkScalar(radius), key.continuous, SkScalar(sigma), offset, paint);
    if (key.alpha > 0) {
        paint.setColor(SkColorSetARGB(uint8_t(key.alpha2), 0, 0, 0));
        paintOuterShadow(target, shape, SkScalar(radius), key.continuous, SkScalar(sigma2), offset2, paint);
    }
    mask.image = surface->makeImageSnapshot();
    if (!mask.image)
        return nullptr;

    masks.push_front(std::move(mask));
    size_t kept = 0;
    size_t count = 0;
    for (auto it = masks.begin(); it != masks.end();) {
        kept += size_t(it->image->width()) * size_t(it->image->height()) * 4;
        if (it != masks.begin() && (++count > kShadowMasks || kept > kShadowMasksBytes))
            it = masks.erase(it);
        else
            ++it;
    }
    return &masks.front();
}

void drawBlurredOuterShadow(Painter& painter, const RectF& rect, double radius, Corners corners, double sigma,
                            Color color, PointF offset)
{
    const double scale = painter.scale();
    paintOuterShadow(painter.canvas(), toSkRect(painter.snappedRect(rect)), SkScalar(radius * scale),
                     corners == Corners::Continuous, SkScalar(sigma * scale),
                     {SkScalar(offset.x * scale), SkScalar(offset.y * scale)},
                     makePaint(color, painter.opacity(), true));
}

// Draws a cached mask around the shape `snapped`, stretching its middle where it has one.
static void drawShadowMask(SkCanvas* canvas, const ShadowMask& mask, const Rect& snapped, const SkPaint& paint)
{
    const int margin = mask.margin;
    int xDivs[2] = {margin + mask.stretchX, margin + mask.stretchX + 1};
    int yDivs[2] = {margin + mask.stretchY, margin + mask.stretchY + 1};
    SkCanvas::Lattice lattice {};
    lattice.fXDivs = mask.stretchX ? xDivs : nullptr;
    lattice.fXCount = mask.stretchX ? 2 : 0;
    lattice.fYDivs = mask.stretchY ? yDivs : nullptr;
    lattice.fYCount = mask.stretchY ? 2 : 0;
    const SkRect destination = SkRect::MakeXYWH(SkScalar(snapped.x - margin), SkScalar(snapped.y - margin),
                                                SkScalar(snapped.width + 2 * margin),
                                                SkScalar(snapped.height + 2 * margin));
    if (lattice.fXCount || lattice.fYCount)
        canvas->drawImageLattice(mask.image.get(), lattice, destination, SkFilterMode::kLinear, &paint);
    else
        canvas->drawImageRect(mask.image, destination, SkSamplingOptions(SkFilterMode::kLinear), &paint);
}

void Painter::drawOuterShadow(const RectF& rect, double radius, Corners corners, double sigma, Color color,
                              PointF offset)
{
    const bool continuous = corners == Corners::Continuous;
    const Rect snapped = snappedRect(rect);
    const SkScalar r = SkScalar(radius * m_scale);
    const SkScalar deviceSigma = SkScalar(sigma * m_scale);
    const SkVector deviceOffset = {SkScalar(offset.x * m_scale), SkScalar(offset.y * m_scale)};
    const SkPaint paint = makePaint(color, m_opacity, true);
    if (!m_canvas->getTotalMatrix().isScaleTranslate() || deviceSigma <= 0) {
        paintOuterShadow(m_canvas, toSkRect(snapped), r, continuous, deviceSigma, deviceOffset, paint);
        return;
    }

    // Continuous corners clamp each axis on their own in roundedRectPath, which the mask's path repeats.
    const double maskRadius = continuous
            ? std::max(double(r), 0.0)
            : std::clamp(double(r), 0.0, std::min(snapped.width, snapped.height) / 2.0);
    ShadowMaskKey key;
    key.context = m_canvas->recordingContext();
    key.radius = sixtyFourths(maskRadius);
    key.sigma = sixtyFourths(deviceSigma);
    key.offsetX = sixtyFourths(deviceOffset.x());
    key.offsetY = sixtyFourths(deviceOffset.y());
    key.continuous = continuous;
    const int inner = shadowMaskInner(key);
    key.width = snapped.width >= 2 * inner + 1 ? 0 : snapped.width;
    key.height = snapped.height >= 2 * inner + 1 ? 0 : snapped.height;
    const ShadowMask* mask = shadowMask(m_canvas, key);
    if (!mask) {
        paintOuterShadow(m_canvas, toSkRect(snapped), r, continuous, deviceSigma, deviceOffset, paint);
        return;
    }

    SkPaint tint;
    tint.setColorFilter(SkColorFilters::Blend(paint.getColor4f(), nullptr, SkBlendMode::kModulate));
    drawShadowMask(m_canvas, *mask, snapped, tint);
}

void Painter::drawOuterShadow(const RectF& rect, double radius, Corners corners, const ShadowLayer& wide,
                              const ShadowLayer& thin)
{
    const bool continuous = corners == Corners::Continuous;
    const Rect snapped = snappedRect(rect);
    const SkScalar r = SkScalar(radius * m_scale);
    const auto device = [this](const ShadowLayer& layer) {
        return std::pair<SkScalar, SkVector>{
                SkScalar(layer.sigma * m_scale),
                {SkScalar(layer.offset.x * m_scale), SkScalar(layer.offset.y * m_scale)}};
    };
    const auto [wideSigma, wideOffset] = device(wide);
    const auto [thinSigma, thinOffset] = device(thin);
    const auto alphaOf = [](const ShadowLayer& layer) {
        return int(std::lround(std::clamp(layer.alpha, 0.0, 1.0) * 255));
    };
    if (!m_canvas->getTotalMatrix().isScaleTranslate() || wideSigma <= 0 || thinSigma <= 0 || alphaOf(wide) == 0
        || alphaOf(thin) == 0) {
        drawOuterShadow(rect, radius, corners, wide.sigma, Color{0, 0, 0, uint8_t(alphaOf(wide))}, wide.offset);
        drawOuterShadow(rect, radius, corners, thin.sigma, Color{0, 0, 0, uint8_t(alphaOf(thin))}, thin.offset);
        return;
    }
    const double maskRadius = continuous
            ? std::max(double(r), 0.0)
            : std::clamp(double(r), 0.0, std::min(snapped.width, snapped.height) / 2.0);
    ShadowMaskKey key;
    key.context = m_canvas->recordingContext();
    key.radius = sixtyFourths(maskRadius);
    key.sigma = sixtyFourths(wideSigma);
    key.offsetX = sixtyFourths(wideOffset.x());
    key.offsetY = sixtyFourths(wideOffset.y());
    key.continuous = continuous;
    key.sigma2 = sixtyFourths(thinSigma);
    key.offset2X = sixtyFourths(thinOffset.x());
    key.offset2Y = sixtyFourths(thinOffset.y());
    key.alpha = alphaOf(wide);
    key.alpha2 = alphaOf(thin);
    const int inner = shadowMaskInner(key);
    key.width = snapped.width >= 2 * inner + 1 ? 0 : snapped.width;
    key.height = snapped.height >= 2 * inner + 1 ? 0 : snapped.height;
    const ShadowMask* mask = shadowMask(m_canvas, key);
    if (!mask) {
        drawOuterShadow(rect, radius, corners, wide.sigma, Color{0, 0, 0, uint8_t(alphaOf(wide))}, wide.offset);
        drawOuterShadow(rect, radius, corners, thin.sigma, Color{0, 0, 0, uint8_t(alphaOf(thin))}, thin.offset);
        return;
    }
    // The opacities are in the mask; only the painter's own opacity is left.
    SkPaint paint;
    paint.setAlphaf(float(m_opacity));
    drawShadowMask(m_canvas, *mask, snapped, paint);
}

void Painter::drawHorizontalLine(double x, double y, double width, Color color, int widthPx)
{
    const int left = toDevice(m_offset.x + x);
    const int right = toDevice(m_offset.x + x + width);
    const int top = toDevice(m_offset.y + y);
    m_canvas->drawRect(toSkRect({left, top, right - left, widthPx}), makePaint(color, m_opacity, false));
}

void Painter::drawVerticalLine(double x, double y, double height, Color color, int widthPx)
{
    const int left = toDevice(m_offset.x + x);
    const int top = toDevice(m_offset.y + y);
    const int bottom = toDevice(m_offset.y + y + height);
    m_canvas->drawRect(toSkRect({left, top, widthPx, bottom - top}), makePaint(color, m_opacity, false));
}

void Painter::drawImage(const SkImage* image, const RectF& rect)
{
    if (!image)
        return;
    const Rect device = deviceRect(rect);
    if (device.width <= 0 || device.height <= 0)
        return;
    SkPaint paint;
    paint.setAlphaf(float(m_opacity));
    const bool shrinks = device.width < image->width() || device.height < image->height();
    const SkSamplingOptions sampling = shrinks ? SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear)
                                               : SkSamplingOptions(SkFilterMode::kLinear);
    m_canvas->drawImageRect(image, toSkRect(device), sampling, &paint);
}

// Copies of the Image pixels drawn lately, by where the pixels were: one
// drawn every frame is copied, and uploaded to the GPU, once while its
// pixels stay the same.
static constexpr size_t kImageCopiesBytes = size_t(8) * 1024 * 1024;
static constexpr size_t kImageCopies = 16;

namespace {

struct ImageCopy
{
    const uint32_t* source;
    sk_sp<SkImage> image;
};

} // namespace

static sk_sp<SkImage> imageCopy(const Image& image)
{
    // 0xAARRGGBB words are BGRA bytes on a little-endian machine.
    const size_t rowBytes = size_t(image.width()) * 4;
    const SkPixmap pixels(SkImageInfo::Make(image.width(), image.height(), kBGRA_8888_SkColorType,
                                            kUnpremul_SkAlphaType),
                          image.bits(), rowBytes);
    const size_t bytes = rowBytes * size_t(image.height());
    if (bytes > kImageCopiesBytes)
        return SkImages::RasterFromPixmapCopy(pixels);

    // Most recently drawn first.
    thread_local std::list<ImageCopy> copies;
    for (auto it = copies.begin(); it != copies.end(); ++it) {
        SkPixmap kept;
        if (it->source != image.bits() || it->image->width() != image.width()
            || it->image->height() != image.height() || !it->image->peekPixels(&kept))
            continue;
        bool same = true;
        for (int y = 0; y < image.height() && same; ++y)
            same = std::memcmp(kept.addr32(0, y), pixels.addr32(0, y), rowBytes) == 0;
        if (!same) {
            copies.erase(it);
            break;
        }
        copies.splice(copies.begin(), copies, it);
        return copies.front().image;
    }
    sk_sp<SkImage> copy = SkImages::RasterFromPixmapCopy(pixels);
    if (!copy)
        return nullptr;
    copies.push_front({image.bits(), copy});
    size_t kept = 0;
    size_t count = 0;
    for (auto it = copies.begin(); it != copies.end();) {
        kept += size_t(it->image->width()) * size_t(it->image->height()) * 4;
        if (++count > kImageCopies || kept > kImageCopiesBytes)
            it = copies.erase(it);
        else
            ++it;
    }
    return copy;
}

void Painter::drawImage(const Image& image, const RectF& rect)
{
    if (image.isNull())
        return;
    const sk_sp<SkImage> pixels = imageCopy(image);
    drawImage(pixels.get(), rect);
}

void Painter::drawImage(const SkImage* image, int x, int y)
{
    if (!image)
        return;
    SkPaint paint;
    paint.setAlphaf(float(m_opacity));
    m_canvas->drawImage(image, SkScalar(x), SkScalar(y), SkSamplingOptions(), &paint);
}

void Painter::drawLine(PointF from, PointF to, Color color, double widthPx)
{
    SkPaint paint = makePaint(color, m_opacity, true);
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(SkScalar(widthPx));
    paint.setStrokeCap(SkPaint::kRound_Cap);
    m_canvas->drawLine(SkScalar((m_offset.x + from.x) * m_scale),
                       SkScalar((m_offset.y + from.y) * m_scale),
                       SkScalar((m_offset.x + to.x) * m_scale),
                       SkScalar((m_offset.y + to.y) * m_scale), paint);
}

} // namespace cutefish::ui
