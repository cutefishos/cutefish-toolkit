// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/icon_loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <utility>

#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include "include/codec/SkCodec.h"
#include "include/codec/SkJpegDecoder.h"
#include "include/codec/SkPngDecoder.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkData.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "modules/skresources/include/SkResources.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGSVG.h"

#include "base/event_loop.h"
#include "base/locale.h"
#include "base/strings.h"
#include "base/thread_pool.h"
#include "ui/application.h"
#include "ui/dated_icon.h"
#include "ui/embedded_files.h"
#include "ui/image_formats.h"
#include "ui/text_context.h"
#include "ui/theme.h"

namespace cutefish::ui {

// Enough for every icon a few windows show at two scales.
static constexpr size_t kCacheLimit = 512;
// ICNS application icons put their plate 824 px wide on a 1024 px canvas; the
// icon theme's plates are 56 of 64. The picture grows by the ratio, around its
// centre, so both plates come out alike.
static constexpr double kIcnsScale = (56.0 / 64) / (824.0 / 1024);
// The icon theme's plate extent (56 of 64, keeping Cutefish's native icon
// sizing and outer margin). Every application icon is clipped to this same
// continuous superellipse silhouette.
static constexpr double kPlateExtent = 56.0 / 64;
// Superellipse exponent matching cutefish-application-plate.svg (max err 0.12px).
static constexpr double kSuperellipseExponent = 4.5;
// Fitting factors relative to the stock 56/64 tile.
static constexpr double kFullBleedScale = 1.02;
static constexpr double kGlyphScale = 0.72;
static constexpr double kSqrt2 = 1.4142135623730950488;
// Drop shadow outside the normalized tile.
static constexpr double kShadowOpacity = 0.22;
static constexpr double kShadowBlur = 0.012;
static constexpr double kShadowOffsetY = 0.01;
// Sampled vertical gradient background rules for non-native app icons.
static constexpr std::array<uint8_t, 3> kGradientFallbackColor = {22, 24, 6}; // #161806
static constexpr int kNearColorDistanceSq = 64 * 64;
static constexpr int kDistinctColorDistanceSq = 40 * 40;
static constexpr double kDarkenFactor = 0.52;
// Below this logical size, or this many device pixels, the weekday is too
// small to read, and the day stands alone in a slot of its own.
static constexpr int kDatedAloneSize = 32;
static constexpr int kDatedAlonePixels = 48;
// Coverage below this is a soft shadow or glow, not the visible part.
static constexpr uint8_t kInkAlpha = 16;
// The drawing size an SVG icon's visible part is measured at.
static constexpr int kInkSize = 256;

static std::string trim(const std::string& text)
{
    const size_t start = text.find_first_not_of(" \t\r\n");
    const size_t end = text.find_last_not_of(" \t\r\n");
    return start == std::string::npos ? std::string() : text.substr(start, end - start + 1);
}

// The value of an attribute in a start tag's attribute text, and where it is.
static std::optional<std::pair<size_t, size_t>> attributeValue(const std::string& attributes, std::string_view name)
{
    for (size_t at = attributes.find(name); at != std::string::npos; at = attributes.find(name, at + 1)) {
        if (at > 0 && !std::isspace(static_cast<unsigned char>(attributes[at - 1])))
            continue;
        size_t i = at + name.size();
        while (i < attributes.size() && std::isspace(static_cast<unsigned char>(attributes[i])))
            ++i;
        if (i >= attributes.size() || attributes[i] != '=')
            continue;
        ++i;
        while (i < attributes.size() && std::isspace(static_cast<unsigned char>(attributes[i])))
            ++i;
        if (i >= attributes.size() || (attributes[i] != '"' && attributes[i] != '\''))
            continue;
        const size_t end = attributes.find(attributes[i], i + 1);
        if (end == std::string::npos)
            return std::nullopt;
        return std::pair{i + 1, end};
    }
    return std::nullopt;
}

// The bounds of path data made of straight lines only (M, L, H, V, Z, in
// either case); nothing for curves or arcs.
static std::optional<SkRect> lineBounds(const std::string& data)
{
    std::optional<SkRect> bounds;
    double x = 0;
    double y = 0;
    double startX = 0;
    double startY = 0;
    char command = 0;
    size_t i = 0;
    const auto skip = [&] {
        while (i < data.size() && (std::isspace(static_cast<unsigned char>(data[i])) || data[i] == ','))
            ++i;
    };
    const auto number = [&](double& out) {
        skip();
        const char* begin = data.c_str() + i;
        char* end = nullptr;
        out = std::strtod(begin, &end);
        if (end == begin)
            return false;
        i += size_t(end - begin);
        return true;
    };
    // By hand: SkRect::join skips the empty rect a point is.
    const auto add = [&] {
        const SkScalar px = SkScalar(x);
        const SkScalar py = SkScalar(y);
        if (!bounds)
            bounds = SkRect::MakeLTRB(px, py, px, py);
        else
            bounds->setLTRB(std::min(bounds->left(), px), std::min(bounds->top(), py), std::max(bounds->right(), px),
                            std::max(bounds->bottom(), py));
    };
    while (true) {
        skip();
        if (i >= data.size())
            break;
        if (std::isalpha(static_cast<unsigned char>(data[i])))
            command = data[i++];
        const bool relative = std::islower(static_cast<unsigned char>(command));
        double a = 0;
        double b = 0;
        switch (base::strings::toAsciiLower(command)) {
        case 'm':
        case 'l':
            if (!number(a) || !number(b))
                return std::nullopt;
            x = relative ? x + a : a;
            y = relative ? y + b : b;
            if (base::strings::toAsciiLower(command) == 'm') {
                startX = x;
                startY = y;
                // Further pairs are lines.
                command = relative ? 'l' : 'L';
            }
            break;
        case 'h':
            if (!number(a))
                return std::nullopt;
            x = relative ? x + a : a;
            break;
        case 'v':
            if (!number(a))
                return std::nullopt;
            y = relative ? y + a : a;
            break;
        case 'z':
            x = startX;
            y = startY;
            break;
        default:
            return std::nullopt;
        }
        add();
    }
    return bounds;
}

// Skia's transform parser requires whitespace or commas between numbers, whereas
// SVG also allows a sign alone (e.g. "translate(-384.57-499.8)").
static std::string spacedTransforms(std::string svg)
{
    for (const char* attribute : {"transform=\"", "transform='", "gradientTransform=\"", "gradientTransform='",
                                  "patternTransform=\"", "patternTransform='"}) {
        const size_t length = std::strlen(attribute);
        for (size_t at = svg.find(attribute); at != std::string::npos;) {
            if (at > 0 && !std::isspace(static_cast<unsigned char>(svg[at - 1]))) {
                at = svg.find(attribute, at + length);
                continue;
            }
            const size_t start = at + length;
            const char quote = attribute[length - 1];
            const size_t end = svg.find(quote, start);
            if (end == std::string::npos)
                break;
            const std::string value = svg.substr(start, end - start);
            std::string spaced;
            spaced.reserve(value.size() + 8);
            for (size_t i = 0; i < value.size(); ++i) {
                if ((value[i] == '-' || value[i] == '+') && i > 0
                    && (std::isdigit(static_cast<unsigned char>(value[i - 1])) || value[i - 1] == '.')) {
                    spaced += ' ';
                }
                spaced += value[i];
            }
            if (spaced.size() != value.size())
                svg.replace(start, value.size(), spaced);
            at = svg.find(attribute, start + spaced.size() + 1);
        }
    }
    return svg;
}

// What Skia's SVG renderer leaves out: <style> rules for
// class selectors, put into each element's style attribute ahead of its own
// declarations, base64 data URIs broken over lines, and sign-separated
// transform numbers.
static std::string prepareSvg(std::string svg)
{
    svg = spacedTransforms(std::move(svg));
    for (size_t at = svg.find("data:"); at != std::string::npos; at = svg.find("data:", at + 5)) {
        const size_t end = svg.find_first_of("\"'", at);
        if (end == std::string::npos)
            break;
        std::string value = svg.substr(at, end - at);
        std::erase_if(value, [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
        svg.replace(at, end - at, value);
    }

    // Skia lays a pattern out in user space whatever its units; one in the
    // bounding box units of the rect it fills gets that box as its transform.
    for (size_t at = svg.find("<pattern"); at != std::string::npos; at = svg.find("<pattern", at + 1)) {
        size_t end = svg.find('>', at);
        if (end == std::string::npos)
            break;
        std::string tag = svg.substr(at, end - at);
        const auto value = [&tag](std::string_view name) {
            const auto found = attributeValue(tag, name);
            return found ? tag.substr(found->first, found->second - found->first) : std::string();
        };
        const std::string units = value("patternUnits");
        if (value("patternContentUnits") != "objectBoundingBox" || (!units.empty() && units != "objectBoundingBox")
            || !value("patternTransform").empty() || value("id").empty())
            continue;
        const size_t use = svg.find("url(#" + value("id") + ")");
        const size_t element = use == std::string::npos ? std::string::npos : svg.rfind('<', use);
        if (element == std::string::npos || svg.find('>', element) < use)
            continue;
        const std::string filler = svg.substr(element, svg.find('>', element) - element);
        std::optional<SkRect> box;
        if (filler.starts_with("<rect")) {
            const auto number = [&filler](std::string_view name, double fallback) {
                const auto found = attributeValue(filler, name);
                return found ? std::atof(filler.substr(found->first, found->second - found->first).c_str()) : fallback;
            };
            box = SkRect::MakeXYWH(SkScalar(number("x", 0)), SkScalar(number("y", 0)), SkScalar(number("width", 0)),
                                   SkScalar(number("height", 0)));
        } else if (filler.starts_with("<path")) {
            // Colloid's shadows fill a rectangle drawn as a path; as a rect it
            // takes the transform like one (Skia's own box for a path gives
            // a one-pixel tile, a uniform grey).
            const auto d = attributeValue(filler, "d");
            if (d) {
                box = lineBounds(filler.substr(d->first, d->second - d->first));
                if (box) {
                    char geometry[160];
                    snprintf(geometry, sizeof(geometry), "x=\"%g\" y=\"%g\" width=\"%g\" height=\"%g\"",
                             double(box->x()), double(box->y()), double(box->width()), double(box->height()));
                    std::string rect = filler;
                    // From the attribute's name to its closing quote.
                    const size_t name = rect.rfind(" d=", d->first);
                    rect.replace(name + 1, d->second + 1 - (name + 1), geometry);
                    rect.replace(0, 5, "<rect");
                    svg.replace(element, filler.size(), rect);
                    // The pattern may come after the element.
                    if (element < at) {
                        at += rect.size() - filler.size();
                        end += rect.size() - filler.size();
                    }
                }
            }
        }
        if (!box || box->width() <= 0 || box->height() <= 0)
            continue;
        char transform[160];
        snprintf(transform, sizeof(transform), " patternTransform=\"matrix(%g 0 0 %g %g %g)\"", double(box->width()),
                 double(box->height()), double(box->x()), double(box->y()));
        svg.insert(end, transform);
    }

    std::unordered_map<std::string, std::string> rules;
    for (size_t at = svg.find("<style"); at != std::string::npos; at = svg.find("<style", at + 1)) {
        const size_t open = svg.find('>', at);
        const size_t close = svg.find("</style>", at);
        if (open == std::string::npos || close == std::string::npos)
            break;
        std::string css = svg.substr(open + 1, close - open - 1);
        for (const char* marker : {"<![CDATA[", "]]>"}) {
            if (const size_t found = css.find(marker); found != std::string::npos)
                css.erase(found, std::strlen(marker));
        }
        size_t from = 0;
        for (size_t brace = css.find('{'); brace != std::string::npos; brace = css.find('{', from)) {
            const size_t end = css.find('}', brace);
            if (end == std::string::npos)
                break;
            // Skia stops at an empty declaration, so they are joined without any.
            std::string declarations;
            std::stringstream parts(css.substr(brace + 1, end - brace - 1));
            std::string part;
            while (std::getline(parts, part, ';')) {
                part = trim(part);
                if (!part.empty())
                    declarations += part + ";";
            }
            std::stringstream selectors(css.substr(from, brace - from));
            std::string selector;
            while (std::getline(selectors, selector, ',')) {
                selector = trim(selector);
                const bool simpleClass = selector.size() > 1 && selector[0] == '.'
                        && selector.find_first_of(" .>+~:[#\t\n", 1) == std::string::npos;
                if (simpleClass)
                    rules[selector.substr(1)] += declarations;
            }
            from = end + 1;
        }
    }
    if (rules.empty())
        return svg;

    std::string out;
    out.reserve(svg.size());
    size_t from = 0;
    for (size_t tag = svg.find('<'); tag != std::string::npos; tag = svg.find('<', from)) {
        const size_t end = svg.find('>', tag);
        if (end == std::string::npos)
            break;
        std::string element = svg.substr(tag, end - tag);
        out.append(svg, from, tag - from);
        from = end;
        const auto classes = attributeValue(element, "class");
        if (element.size() < 2 || !std::isalpha(static_cast<unsigned char>(element[1])) || !classes) {
            out += element;
            continue;
        }
        std::string declarations;
        std::stringstream names(element.substr(classes->first, classes->second - classes->first));
        std::string name;
        while (names >> name) {
            if (const auto rule = rules.find(name); rule != rules.end())
                declarations += rule->second;
        }
        if (!declarations.empty()) {
            if (const auto style = attributeValue(element, "style"))
                element.insert(style->first, declarations);
            else
                element.insert(classes->second + 1, " style=\"" + declarations + "\"");
        }
        out += element;
    }
    out.append(svg, from, std::string::npos);
    return out;
}

// Pictures decoded from data URIs lately, by their URI: application icons
// share one shadow picture.
static constexpr size_t kDataUriImages = 8;

namespace {

class DecodedImageAsset final : public skresources::ImageAsset
{
public:
    explicit DecodedImageAsset(sk_sp<SkImage> image)
        : m_image(std::move(image))
    {
    }

    bool isMultiFrame() override { return false; }
    sk_sp<SkImage> getFrame(float) override { return m_image; }

private:
    sk_sp<SkImage> m_image;
};

class SharedDataUris final : public skresources::ResourceProviderProxyBase
{
public:
    SharedDataUris()
        : ResourceProviderProxyBase(skresources::DataURIResourceProviderProxy::Make(
                  nullptr, skresources::ImageDecodeStrategy::kPreDecode))
    {
    }

    sk_sp<skresources::ImageAsset> loadImageAsset(const char path[], const char name[],
                                                  const char id[]) const override
    {
        if (!name || std::strncmp(name, "data:", 5) != 0)
            return ResourceProviderProxyBase::loadImageAsset(path, name, id);
        const std::string_view uri(name);
        {
            std::lock_guard lock(mutex());
            auto& images = decoded();
            for (auto it = images.begin(); it != images.end(); ++it) {
                if (it->first == uri) {
                    images.splice(images.begin(), images, it);
                    return sk_make_sp<DecodedImageAsset>(it->second);
                }
            }
        }
        const sk_sp<skresources::ImageAsset> asset = ResourceProviderProxyBase::loadImageAsset(path, name, id);
        sk_sp<SkImage> image = asset ? asset->getFrameData(0).image : nullptr;
        if (!image)
            return nullptr;
        std::lock_guard lock(mutex());
        auto& images = decoded();
        images.emplace_front(std::string(uri), image);
        if (images.size() > kDataUriImages)
            images.pop_back();
        return sk_make_sp<DecodedImageAsset>(std::move(image));
    }

private:
    static std::mutex& mutex()
    {
        static std::mutex mutex;
        return mutex;
    }

    // Most recently used first.
    static std::list<std::pair<std::string, sk_sp<SkImage>>>& decoded()
    {
        static std::list<std::pair<std::string, sk_sp<SkImage>>> images;
        return images;
    }
};

} // namespace

static sk_sp<SkSVGDOM> loadSvg(sk_sp<SkData> data)
{
    const std::string text = prepareSvg(std::string(static_cast<const char*>(data->data()), data->size()));
    SkMemoryStream stream(text.data(), text.size(), false);
    // Icons carry their raster parts, such as shadows, as data URIs.
    return SkSVGDOM::Builder().setResourceProvider(sk_make_sp<SharedDataUris>()).make(stream);
}

IconLoader& IconLoader::instance()
{
    static IconLoader loader = [] {
        // Codecs are opt-in: themes ship PNG files and PNG data inside SVG files.
        SkCodecs::Register(SkPngDecoder::Decoder());
        SkCodecs::Register(SkJpegDecoder::Decoder());
        return IconLoader();
    }();
    return loader;
}

sk_sp<SkImage> IconLoader::cached(const std::string& key)
{
    const auto it = m_index.find(key);
    if (it == m_index.end())
        return nullptr;
    m_images.splice(m_images.end(), m_images, it->second);
    return it->second->second;
}

void IconLoader::store(const std::string& key, sk_sp<SkImage> image)
{
    if (const auto it = m_index.find(key); it != m_index.end()) {
        it->second->second = std::move(image);
        m_images.splice(m_images.end(), m_images, it->second);
        return;
    }
    m_images.emplace_back(key, std::move(image));
    m_index[key] = std::prev(m_images.end());
    while (m_images.size() > kCacheLimit) {
        m_index.erase(m_images.front().first);
        m_images.pop_front();
    }
}

static sk_sp<SkImage> renderSvg(const sk_sp<SkSVGDOM>& svg, int size, const Color* tint, int height = 0)
{
    const int width = size;
    if (height <= 0)
        height = size;
    if (!svg || width <= 0)
        return nullptr;
    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height));
    if (!surface)
        return nullptr;
    SkCanvas* canvas = surface->getCanvas();
    canvas->clear(SK_ColorTRANSPARENT);
    // The drawing fills the size it is drawn at, whatever size its file
    // declares: the view box, or the file's own size without one, fits centred,
    // keeping its aspect whatever the file asks.
    if (SkSVGSVG* root = svg->getRoot()) {
        const SkSVGLength fileWidth = root->getWidth();
        const SkSVGLength fileHeight = root->getHeight();
        const auto absolute = [](const SkSVGLength& length) {
            return length.value() > 0 && (length.unit() == SkSVGLength::Unit::kNumber
                                          || length.unit() == SkSVGLength::Unit::kPX);
        };
        if (!root->getViewBox().has_value() && absolute(fileWidth) && absolute(fileHeight))
            root->setViewBox(SkRect::MakeWH(fileWidth.value(), fileHeight.value()));
        root->setPreserveAspectRatio(SkSVGPreserveAspectRatio());
        root->setWidth(SkSVGLength(100, SkSVGLength::Unit::kPercentage));
        root->setHeight(SkSVGLength(100, SkSVGLength::Unit::kPercentage));
    }
    svg->setContainerSize(SkSize::Make(SkScalar(width), SkScalar(height)));
    if (tint) {
        // A single-colour glyph takes the colour wherever it has coverage.
        SkPaint paint;
        paint.setColorFilter(SkColorFilters::Blend(tint->argb(), SkBlendMode::kSrcIn));
        canvas->saveLayer(nullptr, &paint);
        svg->render(canvas);
        canvas->restore();
    } else {
        svg->render(canvas);
    }
    return surface->makeImageSnapshot();
}

sk_sp<SkImage> IconLoader::glyph(const std::string& name, int size, Color color, double scale)
{
    // At 12 logical pixels and below the chevrons thin to under one; they
    // have heavier drawings for that.
    std::string file = name;
    if (size / scale <= 12 + 1e-6 && name.starts_with("chevron-"))
        file += "-small";
    char suffix[48];
    snprintf(suffix, sizeof(suffix), "@%d#%08x", size, color.argb());
    const std::string key = "glyph:" + file + suffix;
    if (sk_sp<SkImage> image = cached(key))
        return image;

    sk_sp<SkData> data;
    if (const auto it = m_glyphs.find(name); it != m_glyphs.end()) {
        data = SkData::MakeWithoutCopy(it->second.data(), it->second.size());
    } else {
        const EmbeddedFile* embedded = findEmbeddedFile((file + ".svg").c_str());
        if (!embedded)
            embedded = findEmbeddedFile((name + ".svg").c_str());
        if (!embedded)
            return nullptr;
        data = SkData::MakeWithoutCopy(embedded->data, embedded->size);
    }
    sk_sp<SkImage> image = renderSvg(loadSvg(std::move(data)), size, &color);
    if (image)
        store(key, image);
    return image;
}

// An ICNS file's picture for the size, as a desktop entry's Icon may name
// one; any other file as it is.
static sk_sp<SkData> iconFileData(const std::string& path, int pixels, bool* icns = nullptr)
{
    sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str());
    if (!data)
        return nullptr;
    const std::string_view bytes(static_cast<const char*>(data->data()), data->size());
    if (!image_formats::isIcns(bytes))
        return data;
    if (icns)
        *icns = true;
    const std::string_view png = image_formats::icnsPng(bytes, int(std::ceil(pixels * kIcnsScale)));
    if (png.empty())
        return nullptr;
    return SkData::MakeSubset(data.get(), size_t(png.data() - bytes.data()), png.size());
}

static SkRect appTileRect(int size)
{
    const double extent = size * kPlateExtent;
    const double inset = (size - extent) / 2.0;
    return SkRect::MakeXYWH(SkScalar(inset), SkScalar(inset), SkScalar(extent), SkScalar(extent));
}

static SkPath superellipsePath(const SkRect& rect, double exponent)
{
    if (rect.isEmpty())
        return {};
    constexpr int kSteps = 512;
    constexpr double kTwoPi = 6.28318530717958647692;
    const double power = 2.0 / std::max(2.0, exponent);
    const double rx = rect.width() / 2.0;
    const double ry = rect.height() / 2.0;
    const double cx = rect.centerX();
    const double cy = rect.centerY();
    SkPathBuilder path;
    for (int i = 0; i < kSteps; ++i) {
        const double angle = kTwoPi * i / kSteps;
        const double cosine = std::cos(angle);
        const double sine = std::sin(angle);
        const double x = cx + rx * (cosine >= 0 ? 1.0 : -1.0) * std::pow(std::abs(cosine), power);
        const double y = cy + ry * (sine >= 0 ? 1.0 : -1.0) * std::pow(std::abs(sine), power);
        if (i == 0)
            path.moveTo(SkScalar(x), SkScalar(y));
        else
            path.lineTo(SkScalar(x), SkScalar(y));
    }
    path.close();
    return path.detach();
}

static void drawTileShadow(SkCanvas* canvas, const SkPath& tilePath, int size)
{
    if (!canvas || tilePath.isEmpty())
        return;
    SkPaint shadow;
    shadow.setAntiAlias(true);
    shadow.setColor(SkColorSetARGB(uint8_t(std::lround(255.0 * kShadowOpacity)), 0, 0, 0));
    shadow.setMaskFilter(
        SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, SkScalar(std::max(0.5, size * kShadowBlur))));
    canvas->save();
    canvas->translate(0, SkScalar(size * kShadowOffsetY));
    canvas->drawPath(tilePath, shadow);
    canvas->restore();
}

static bool readRgbaUnpremul(const sk_sp<SkImage>& image, SkBitmap& out)
{
    if (!image)
        return false;
    const SkImageInfo info = SkImageInfo::Make(image->width(), image->height(), kRGBA_8888_SkColorType,
                                               kUnpremul_SkAlphaType);
    return out.tryAllocPixels(info) && image->readPixels(out.pixmap(), 0, 0);
}

static sk_sp<SkImage> downsampleImage(const sk_sp<SkImage>& image, int maxSide)
{
    if (!image)
        return nullptr;
    const int w = image->width();
    const int h = image->height();
    if (w <= maxSide && h <= maxSide)
        return image;
    const double scale = double(maxSide) / std::max(w, h);
    const int tw = std::max(1, int(std::lround(w * scale)));
    const int th = std::max(1, int(std::lround(h * scale)));
    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(tw, th));
    if (!surface)
        return image;
    surface->getCanvas()->clear(SK_ColorTRANSPARENT);
    surface->getCanvas()->drawImageRect(image, SkRect::MakeIWH(tw, th),
                                        SkSamplingOptions(SkFilterMode::kLinear));
    return surface->makeImageSnapshot();
}

struct MeasuredIcon
{
    SkIRect alphaBounds = SkIRect::MakeEmpty();
    SkIRect opaqueBounds = SkIRect::MakeEmpty();
    bool fullSurface = false;
    bool nearFullCircle = false;
    double centroidX = 0.5;
    double centroidY = 0.5;
};

static std::optional<MeasuredIcon> measureIcon(const SkBitmap& rgba)
{
    const int width = rgba.width();
    const int height = rgba.height();
    if (width <= 0 || height <= 0)
        return std::nullopt;

    int left = INT_MAX;
    int top = INT_MAX;
    int right = INT_MIN;
    int bottom = INT_MIN;
    int oLeft = INT_MAX;
    int oTop = INT_MAX;
    int oRight = INT_MIN;
    int oBottom = INT_MIN;
    for (int y = 0; y < height; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(rgba.getAddr(0, y));
        for (int x = 0; x < width; ++x) {
            const uint8_t a = row[x * 4 + 3];
            if (a < kInkAlpha)
                continue;
            left = std::min(left, x);
            right = std::max(right, x + 1);
            top = std::min(top, y);
            bottom = std::max(bottom, y + 1);
            if (a >= 128) {
                oLeft = std::min(oLeft, x);
                oRight = std::max(oRight, x + 1);
                oTop = std::min(oTop, y);
                oBottom = std::max(oBottom, y + 1);
            }
        }
    }
    if (left == INT_MAX)
        return std::nullopt;

    MeasuredIcon result;
    result.alphaBounds = SkIRect::MakeLTRB(left, top, right, bottom);
    result.opaqueBounds = oLeft == INT_MAX ? result.alphaBounds : SkIRect::MakeLTRB(oLeft, oTop, oRight, oBottom);

    // Probe 24 points along each side (18%..82%) up to 35% inward for alpha >= 220.
    const int minSide = std::min(width, height);
    const int depth = std::max(1, int(minSide * 0.35));
    std::array<std::vector<double>, 4> distances;
    for (int side = 0; side < 4; ++side) {
        const bool horizontal = (side == 0 || side == 2);
        const int span = horizontal ? width : height;
        for (int i = 0; i < 24; ++i) {
            const int pos = int(std::lround((0.18 + 0.64 * i / 23.0) * (span - 1)));
            for (int d = 0; d < depth; ++d) {
                int x = 0;
                int y = 0;
                switch (side) {
                case 0: x = pos; y = d; break;               // top
                case 1: x = width - 1 - d; y = pos; break;   // right
                case 2: x = pos; y = height - 1 - d; break;  // bottom
                default: x = d; y = pos; break;              // left
                }
                const uint8_t* px = static_cast<const uint8_t*>(rgba.getAddr(x, y));
                if (px[3] >= 220) {
                    distances[side].push_back(double(d) / double(minSide));
                    break;
                }
            }
        }
    }

    bool enoughForFull = true;
    bool closeToSides = true;
    bool enoughForCircle = true;
    bool curvedEnough = true;
    bool circleRadiusOk = true;
    double minMean = 1e9;
    double maxMean = -1e9;
    for (int side = 0; side < 4; ++side) {
        const auto& samples = distances[side];
        if (samples.size() < 18)
            enoughForFull = false;
        if (samples.size() < 22)
            enoughForCircle = false;
        if (samples.empty())
            continue;
        auto [mn, mx] = std::minmax_element(samples.begin(), samples.end());
        double sum = 0;
        for (double v : samples)
            sum += v;
        const double mean = sum / double(samples.size());
        minMean = std::min(minMean, mean);
        maxMean = std::max(maxMean, mean);
        if (mean > 0.11)
            closeToSides = false;
        if (*mx - *mn < 0.05)
            curvedEnough = false;
        if (mean > 0.16)
            circleRadiusOk = false;
    }
    result.fullSurface = enoughForFull && closeToSides;

    const double bw = result.alphaBounds.width();
    const double bh = result.alphaBounds.height();
    const bool largeEnough = std::min(bw / width, bh / height) >= 0.78;
    const bool nearlySquare = std::abs(bw - bh) / std::max(bw, bh) <= 0.12;
    const bool centered = std::abs((left + right) / 2.0 - width / 2.0) / width <= 0.08
            && std::abs((top + bottom) / 2.0 - height / 2.0) / height <= 0.08;
    bool radialUniform = false;
    if (largeEnough && nearlySquare && centered && enoughForCircle && curvedEnough
        && circleRadiusOk && (maxMean - minMean) <= 0.06) {
        // Verify true circular uniformity along 48 rays so irregular character
        // silhouettes (like Aeri's ghost) are not zoomed and clipped as circles.
        constexpr int kRays = 48;
        constexpr double kTwoPi = 6.28318530717958647692;
        const double cx = (left + right) / 2.0;
        const double cy = (top + bottom) / 2.0;
        const double rx = bw / 2.0;
        const double ry = bh / 2.0;
        std::array<double, kRays> radii{};
        double minR = 1.0;
        double sumR = 0.0;
        for (int k = 0; k < kRays; ++k) {
            const double angle = kTwoPi * k / kRays;
            const double ca = std::cos(angle);
            const double sa = std::sin(angle);
            double hit = 0.0;
            for (int step = 100; step > 0; --step) {
                const double t = step / 100.0;
                const int px = int(std::lround(cx + ca * rx * t));
                const int py = int(std::lround(cy + sa * ry * t));
                if (px >= 0 && px < width && py >= 0 && py < height) {
                    const uint8_t* p = static_cast<const uint8_t*>(rgba.getAddr(px, py));
                    if (p[3] >= 220) {
                        hit = t;
                        break;
                    }
                }
            }
            radii[size_t(k)] = hit;
            minR = std::min(minR, hit);
            sumR += hit;
        }
        const double meanR = sumR / kRays;
        double varR = 0.0;
        for (double r : radii)
            varR += (r - meanR) * (r - meanR);
        const double stdR = std::sqrt(varR / kRays);
        radialUniform = (minR >= 0.90 && stdR <= 0.035);
    }
    result.nearFullCircle = radialUniform;

    // Optical centroid inside alphaBounds (equivalent to resizing cropped alpha to 32x32).
    double totalWeight = 0;
    double sumX = 0;
    double sumY = 0;
    for (int y = result.alphaBounds.top(); y < result.alphaBounds.bottom(); ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(rgba.getAddr(0, y));
        const double ny = (y - result.alphaBounds.top() + 0.5) / bh;
        for (int x = result.alphaBounds.left(); x < result.alphaBounds.right(); ++x) {
            const uint8_t a = row[x * 4 + 3];
            if (a == 0)
                continue;
            const double nx = (x - result.alphaBounds.left() + 0.5) / bw;
            totalWeight += a;
            sumX += nx * a;
            sumY += ny * a;
        }
    }
    if (totalWeight > 0) {
        result.centroidX = sumX / totalWeight;
        result.centroidY = sumY / totalWeight;
    }
    return result;
}

static double hsvSaturation(const std::array<uint8_t, 3>& rgb)
{
    const double r = rgb[0] / 255.0;
    const double g = rgb[1] / 255.0;
    const double b = rgb[2] / 255.0;
    const double maxC = std::max({r, g, b});
    const double minC = std::min({r, g, b});
    return maxC <= 0.0 ? 0.0 : (maxC - minC) / maxC;
}

static double hsvValue(const std::array<uint8_t, 3>& rgb)
{
    return std::max({rgb[0], rgb[1], rgb[2]}) / 255.0;
}

static bool isWhitishColor(const std::array<uint8_t, 3>& rgb)
{
    return hsvSaturation(rgb) <= 0.3 && hsvValue(rgb) >= 0.9;
}

static int colorDistanceSq(const std::array<uint8_t, 3>& a, const std::array<uint8_t, 3>& b)
{
    const int dr = int(a[0]) - int(b[0]);
    const int dg = int(a[1]) - int(b[1]);
    const int db = int(a[2]) - int(b[2]);
    return dr * dr + dg * dg + db * db;
}

static std::array<uint8_t, 3> darkenColor(const std::array<uint8_t, 3>& rgb)
{
    return {uint8_t(std::lround(rgb[0] * kDarkenFactor)),
            uint8_t(std::lround(rgb[1] * kDarkenFactor)),
            uint8_t(std::lround(rgb[2] * kDarkenFactor))};
}

static std::pair<std::array<uint8_t, 3>, std::array<uint8_t, 3>> sampledGradientStops(const sk_sp<SkImage>& picture)
{
    const sk_sp<SkImage> small = downsampleImage(picture, 96);
    SkBitmap rgba;
    if (!readRgbaUnpremul(small, rgba))
        return {darkenColor(kGradientFallbackColor), darkenColor(kGradientFallbackColor)};

    using Bucket = std::vector<std::array<uint8_t, 3>>;
    std::unordered_map<uint32_t, Bucket> buckets;
    for (int y = 0; y < rgba.height(); ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(rgba.getAddr(0, y));
        for (int x = 0; x < rgba.width(); ++x) {
            if (row[x * 4 + 3] < 200)
                continue;
            const std::array<uint8_t, 3> color = {row[x * 4], row[x * 4 + 1], row[x * 4 + 2]};
            const uint32_t key = (uint32_t(color[0] / 16) << 16) | (uint32_t(color[1] / 16) << 8)
                    | uint32_t(color[2] / 16);
            buckets[key].push_back(color);
        }
    }
    if (buckets.empty())
        return {darkenColor(kGradientFallbackColor), darkenColor(kGradientFallbackColor)};

    std::vector<std::pair<size_t, std::array<uint8_t, 3>>> representatives;
    representatives.reserve(buckets.size());
    std::vector<uint8_t> channel;
    for (auto& [key, colors] : buckets) {
        (void)key;
        std::array<uint8_t, 3> median{};
        for (size_t c = 0; c < 3; ++c) {
            channel.resize(colors.size());
            for (size_t i = 0; i < colors.size(); ++i)
                channel[i] = colors[i][c];
            const size_t mid = channel.size() / 2;
            std::nth_element(channel.begin(), channel.begin() + ptrdiff_t(mid), channel.end());
            median[c] = channel[mid];
        }
        representatives.emplace_back(colors.size(), median);
    }
    std::sort(representatives.begin(), representatives.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first)
            return a.first > b.first;
        return a.second < b.second;
    });

    std::vector<std::array<uint8_t, 3>> chromatic;
    for (const auto& [count, color] : representatives) {
        (void)count;
        if (hsvSaturation(color) >= 0.2)
            chromatic.push_back(color);
    }
    std::vector<std::array<uint8_t, 3>> candidates;
    if (!chromatic.empty()) {
        candidates = std::move(chromatic);
    } else {
        candidates.reserve(representatives.size());
        for (const auto& [count, color] : representatives) {
            (void)count;
            candidates.push_back(color);
        }
    }

    const std::array<uint8_t, 3> first = candidates.front();
    std::array<uint8_t, 3> second = first;
    for (size_t i = 1; i < candidates.size(); ++i) {
        if (colorDistanceSq(first, candidates[i]) >= kDistinctColorDistanceSq) {
            second = candidates[i];
            break;
        }
    }

    const std::array<uint8_t, 3> top = isWhitishColor(first) ? kGradientFallbackColor : first;
    std::array<uint8_t, 3> bottom = isWhitishColor(second) ? kGradientFallbackColor : second;
    if (colorDistanceSq(top, bottom) < kNearColorDistanceSq)
        bottom = kGradientFallbackColor;
    return {darkenColor(top), darkenColor(bottom)};
}

static sk_sp<SkImage> gradientImage(const std::array<uint8_t, 3>& top, const std::array<uint8_t, 3>& bottom,
                                    int height)
{
    height = std::max(1, height);
    SkBitmap bitmap;
    const SkImageInfo info = SkImageInfo::Make(1, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    if (!bitmap.tryAllocPixels(info))
        return nullptr;
    for (int y = 0; y < height; ++y) {
        const double blend = height > 1 ? double(y) / double(height - 1) : 0.0;
        uint8_t* px = static_cast<uint8_t*>(bitmap.getAddr(0, y));
        px[0] = uint8_t(std::lround(top[0] * (1.0 - blend) + bottom[0] * blend));
        px[1] = uint8_t(std::lround(top[1] * (1.0 - blend) + bottom[1] * blend));
        px[2] = uint8_t(std::lround(top[2] * (1.0 - blend) + bottom[2] * blend));
        px[3] = 255;
    }
    bitmap.setImmutable();
    return bitmap.asImage();
}

// Clips an already-rendered icon (e.g. a native Cutefish SVG or live Calendar)
// to the canonical 56/64 superellipse mask so every app icon shares the exact
// same outer silhouette and corner curvature.
static sk_sp<SkImage> clipToAppShape(const sk_sp<SkImage>& image, int size, bool withShadow)
{
    if (!image || size <= 0)
        return image;
    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(size, size));
    if (!surface)
        return image;
    SkCanvas* canvas = surface->getCanvas();
    canvas->clear(SK_ColorTRANSPARENT);
    const SkPath tilePath = superellipsePath(appTileRect(size), kSuperellipseExponent);
    if (withShadow)
        drawTileShadow(canvas, tilePath, size);
    canvas->save();
    canvas->clipPath(tilePath, true);
    canvas->drawImageRect(image, SkRect::MakeIWH(size, size), SkSamplingOptions(SkFilterMode::kLinear));
    canvas->restore();
    return surface->makeImageSnapshot();
}

// Normalizes a non-native application icon onto the stock 56/64 tile using the
// canonical superellipse mask, soft drop shadow, sampled dark vertical
// gradient, and full-bleed / near-full-circle / centroid-centered glyph rules.
static sk_sp<SkImage> renderNormalizedAppIcon(sk_sp<SkData> data, bool svg, int size)
{
    sk_sp<SkSVGDOM> drawing;
    sk_sp<SkImage> picture;
    if (svg) {
        drawing = loadSvg(std::move(data));
        picture = renderSvg(drawing, kInkSize, nullptr);
    } else if (std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(std::move(data))) {
        picture = std::get<0>(codec->getImage());
    }
    if (!picture)
        return nullptr;

    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(size, size));
    if (!surface)
        return nullptr;
    SkCanvas* canvas = surface->getCanvas();
    canvas->clear(SK_ColorTRANSPARENT);

    const SkRect tileRect = appTileRect(size);
    const SkPath tilePath = superellipsePath(tileRect, kSuperellipseExponent);
    drawTileShadow(canvas, tilePath, size);

    const auto [topColor, bottomColor] = sampledGradientStops(picture);
    const sk_sp<SkImage> background = gradientImage(topColor, bottomColor, std::max(1, int(std::ceil(tileRect.height()))));

    canvas->save();
    canvas->clipPath(tilePath, true);
    if (background)
        canvas->drawImageRect(background, tileRect, SkSamplingOptions(SkFilterMode::kLinear));

    SkBitmap rgba;
    const std::optional<MeasuredIcon> measured = readRgbaUnpremul(picture, rgba) ? measureIcon(rgba) : std::nullopt;
    if (!measured) {
        canvas->restore();
        return surface->makeImageSnapshot();
    }

    const SkRect ink = SkRect::Make(measured->fullSurface ? measured->opaqueBounds : measured->alphaBounds);
    const double scaleFactor = measured->nearFullCircle ? kFullBleedScale * kSqrt2
                             : measured->fullSurface    ? kFullBleedScale
                                                        : kGlyphScale;
    const double tileSize = tileRect.width();
    const double factor = tileSize * scaleFactor / std::max(ink.width(), ink.height());
    const double drawWidth = ink.width() * factor;
    const double drawHeight = ink.height() * factor;

    const double drawLeft = (measured->fullSurface || measured->nearFullCircle)
            ? tileRect.centerX() - drawWidth / 2.0
            : tileRect.centerX() - drawWidth * measured->centroidX;
    const double drawTop = (measured->fullSurface || measured->nearFullCircle)
            ? tileRect.centerY() - drawHeight / 2.0
            : tileRect.centerY() - drawHeight * measured->centroidY;

    if (drawing) {
        // Re-render vector artwork at the exact scaled size so edges stay sharp.
        const double drawn = kInkSize * factor;
        canvas->translate(SkScalar(drawLeft - ink.left() * factor),
                          SkScalar(drawTop - ink.top() * factor));
        drawing->setContainerSize(SkSize::Make(SkScalar(drawn), SkScalar(drawn)));
        drawing->render(canvas);
    } else {
        // The cubic filter reads 4 x 4 pixels, too few for a picture several
        // times larger: halve first so each pixel is the mean of four.
        SkRect source = ink;
        double remaining = factor;
        while (remaining < 0.5) {
            const int width = std::max(1, picture->width() / 2);
            const int height = std::max(1, picture->height() / 2);
            sk_sp<SkSurface> half = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height));
            if (!half)
                return nullptr;
            half->getCanvas()->clear(SK_ColorTRANSPARENT);
            half->getCanvas()->drawImageRect(picture, SkRect::MakeIWH(width, height),
                                             SkSamplingOptions(SkFilterMode::kLinear));
            source = SkRect::MakeLTRB(source.left() * width / picture->width(),
                                      source.top() * height / picture->height(),
                                      source.right() * width / picture->width(),
                                      source.bottom() * height / picture->height());
            remaining *= double(picture->width()) / width;
            picture = half->makeImageSnapshot();
        }
        const SkRect target = SkRect::MakeXYWH(SkScalar(drawLeft), SkScalar(drawTop),
                                               SkScalar(drawWidth), SkScalar(drawHeight));
        const SkSamplingOptions sampling = remaining < 1 ? SkSamplingOptions(SkCubicResampler::Mitchell())
                                                         : SkSamplingOptions(SkFilterMode::kLinear);
        SkPaint paint;
        paint.setAntiAlias(true);
        canvas->drawImageRect(picture, source, target, sampling, &paint, SkCanvas::kStrict_SrcRectConstraint);
    }
    canvas->restore();
    return surface->makeImageSnapshot();
}

// A dated drawing at a size with the date in its slots: the weekday over the
// day, or the day alone in its own slot. On the application's thread, for
// the fonts; null without an application or the slots.
static sk_sp<SkImage> renderDated(const std::string& path, int size, bool alone, const base::CalendarDate& date)
{
    Application* application = Application::instance();
    sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str());
    const sk_sp<SkSVGDOM> svg = data ? loadSvg(std::move(data)) : nullptr;
    if (!application || !svg || !svg->getRoot() || size <= 0)
        return nullptr;
    const std::optional<DateSlots> slots = takeDateSlots(*svg);
    const std::optional<SkRect> viewBox = svg->getRoot()->getViewBox();
    if (!slots || !viewBox || viewBox->isEmpty())
        return nullptr;

    const sk_sp<SkImage> drawing = renderSvg(svg, size, nullptr);
    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(size, size));
    if (!drawing || !surface)
        return nullptr;
    SkCanvas* canvas = surface->getCanvas();
    canvas->clear(SK_ColorTRANSPARENT);
    canvas->drawImage(drawing, 0, 0);
    // As the drawing fits its size: the view box centred, its aspect kept.
    const SkMatrix fit = SkMatrix::RectToRect(*viewBox, SkRect::MakeWH(SkScalar(size), SkScalar(size)),
                                              SkMatrix::kCenter_ScaleToFit);
    drawDate(canvas, application->text(), *slots, fit, alone, date);
    return clipToAppShape(surface->makeImageSnapshot(), size, true);
}

// The clock the date's timer runs on: std::time reads a coarser one, which
// may still show the second before midnight as the timer fires.
static std::time_t wallClockSeconds()
{
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    return now.tv_sec;
}

sk_sp<SkImage> IconLoader::datedIcon(const Resolved& resolved, const std::string& key, int size, int pixels)
{
    if (resolved.dated.empty())
        return nullptr;
    const base::CalendarDate today = base::DateTime::fromSecondsSinceEpoch(wallClockSeconds()).date;
    sk_sp<SkImage> image = renderDated(resolved.dated, pixels, size < kDatedAloneSize || pixels < kDatedAlonePixels, today);
    if (!image)
        return nullptr;
    store(key, image);
    m_datedKeys.insert(key);
    watchDate();
    return image;
}

void IconLoader::forgetDated()
{
    for (const std::string& key : m_datedKeys) {
        if (const auto it = m_index.find(key); it != m_index.end()) {
            m_images.erase(it->second);
            m_index.erase(it);
        }
    }
    m_datedKeys.clear();
}

void IconLoader::watchDate()
{
    Application* application = Application::instance();
    if (m_dateFd >= 0 || !application)
        return;
    m_dateFd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (m_dateFd < 0)
        return;
    base::EventLoop& loop = application->loop();
    loop.watch(m_dateFd, EPOLLIN, [this](uint32_t) {
        uint64_t expirations = 0;
        // Fails with ECANCELED when the system time was set.
        [[maybe_unused]] const ssize_t size = read(m_dateFd, &expirations, sizeof(expirations));
        forgetDated();
        armDateTimer();
        if (Application* application = Application::instance())
            application->themeChanged();
    });
    loop.addDestroyHook([this] {
        close(m_dateFd);
        m_dateFd = -1;
    });
    armDateTimer();
}

void IconLoader::armDateTimer()
{
    const std::time_t now = wallClockSeconds();
    std::tm midnight{};
    localtime_r(&now, &midnight);
    midnight.tm_mday += 1;
    midnight.tm_hour = 0;
    midnight.tm_min = 0;
    midnight.tm_sec = 0;
    midnight.tm_isdst = -1;
    itimerspec spec{};
    // Never at once again, were the next day's start not ahead.
    spec.it_value.tv_sec = std::max(std::mktime(&midnight), now + 60);
    timerfd_settime(m_dateFd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &spec, nullptr);
}

sk_sp<SkImage> IconLoader::rasterise(const std::string& path, int size, const Color* tint, const std::string& plate,
                                      bool clipAppShape, bool normalizeAppIcon)
{
    bool icns = false;
    sk_sp<SkData> data = iconFileData(path, size, &icns);
    if (!data)
        return nullptr;
    if ((normalizeAppIcon || !plate.empty()) && !icns && !tint)
        return renderNormalizedAppIcon(std::move(data), path.ends_with(".svg"), size);
    if (path.ends_with(".svg")) {
        sk_sp<SkImage> rendered = renderSvg(loadSvg(std::move(data)), size, tint);
        return (clipAppShape && !tint) ? clipToAppShape(rendered, size, true) : rendered;
    }

    std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(std::move(data));
    if (!codec)
        return nullptr;
    auto [decoded, result] = codec->getImage();
    if (!decoded)
        return nullptr;
    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(size, size));
    if (!surface)
        return nullptr;
    SkCanvas* canvas = surface->getCanvas();
    canvas->clear(SK_ColorTRANSPARENT);
    const SkScalar extent = SkScalar(icns ? size * kIcnsScale : size);
    // A larger picture is scaled down smoothly; a smaller
    // one stays as it is and the item stretches it, sampled linearly.
    const bool larger = decoded->width() > extent || decoded->height() > extent;
    const SkSamplingOptions sampling = larger ? SkSamplingOptions(SkCubicResampler::Mitchell())
                                              : SkSamplingOptions(SkFilterMode::kLinear);
    const SkScalar inset = (SkScalar(size) - extent) / 2;
    if (icns && !tint) {
        canvas->save();
        canvas->clipPath(superellipsePath(appTileRect(size), kSuperellipseExponent), true);
        canvas->drawImageRect(decoded, SkRect::MakeXYWH(inset, inset, extent, extent), sampling);
        canvas->restore();
        return surface->makeImageSnapshot();
    }
    canvas->drawImageRect(decoded, SkRect::MakeXYWH(inset, inset, extent, extent), sampling);
    sk_sp<SkImage> resultImage = surface->makeImageSnapshot();
    return (clipAppShape && !tint) ? clipToAppShape(resultImage, size, true) : resultImage;
}

void IconLoader::registerGlyph(const std::string& name, std::string svg)
{
    m_glyphs[name] = std::move(svg);
    // Drawings of the name made before are stale.
    for (auto it = m_images.begin(); it != m_images.end();) {
        if (it->first.starts_with("glyph:" + name + "@")) {
            m_index.erase(it->first);
            it = m_images.erase(it);
        } else {
            ++it;
        }
    }
}

sk_sp<SkImage> IconLoader::renderSvgFile(const std::string& path, int width, int height)
{
    return renderSvgData(SkData::MakeFromFileName(path.c_str()), width, height);
}

sk_sp<SkImage> IconLoader::renderSvgData(sk_sp<SkData> data, int width, int height)
{
    // The codecs for data URIs register with the loader.
    instance();
    return data ? renderSvg(loadSvg(std::move(data)), width, nullptr, height) : nullptr;
}

sk_sp<SkImage> IconLoader::svg(const std::string& path, int width, int height, const Color* tint)
{
    char suffix[64];
    snprintf(suffix, sizeof(suffix), "@%dx%d#%08x%s", width, height, tint ? tint->argb() : 0, tint ? "t" : "");
    const std::string key = "svg:" + path + suffix;
    if (sk_sp<SkImage> image = cached(key))
        return image;
    sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str());
    if (!data)
        return nullptr;
    sk_sp<SkImage> image = renderSvg(loadSvg(std::move(data)), width, tint, height);
    if (image)
        store(key, image);
    return image;
}

sk_sp<SkImage> IconLoader::pixmap(const std::string& name, int pixels)
{
    if (pixels <= 0)
        return nullptr;
    const std::string key = "pixmap:" + Theme::current().iconTheme + "/" + name + "@" + std::to_string(pixels);
    if (sk_sp<SkImage> image = cached(key))
        return image;
    const Resolved resolved = resolve(name, pixels, 1);
    const std::string& path = resolved.path;
    if (path.empty())
        return nullptr;
    if (sk_sp<SkImage> dated = datedIcon(resolved, key, pixels, pixels))
        return dated;
    sk_sp<SkImage> image;
    if (path.ends_with(".svg") || !resolved.plate.empty() || resolved.appShape || resolved.normalize) {
        image = rasterise(path, pixels, nullptr, resolved.plate, resolved.appShape, resolved.normalize);
    } else if (bool icns = false; sk_sp<SkData> data = iconFileData(path, pixels, &icns)) {
        // A larger picture is scaled down and a smaller one left as it is.
        if (std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(std::move(data))) {
            auto [decoded, result] = codec->getImage();
            if (decoded && (icns || decoded->width() > pixels || decoded->height() > pixels))
                image = rasterise(path, pixels, nullptr);
            else
                image = decoded;
        }
    }
    if (image)
        store(key, image);
    return image;
}

// A theme may keep, beside a directory, the same drawings fitted to the pixel
// grid of one raster size: "20@30px" beside "20" holds them for 30 pixels. A
// drawing fitted to half the pixels, or a quarter, doubles onto the grid too.
static std::string fittedDrawing(const std::string& path, int pixels)
{
    const std::filesystem::path file(path);
    for (int fit = pixels; fit > 0; fit /= 2) {
        std::filesystem::path fitted = file.parent_path();
        fitted += "@" + std::to_string(fit) + "px";
        fitted /= file.filename();
        std::error_code error;
        if (std::filesystem::is_regular_file(fitted, error))
            return fitted.string();
        if (fit % 2 != 0)
            break;
    }
    return path;
}

sk_sp<SkImage> IconLoader::themeIcon(const std::string& name, int size, int iconScale, int pixels)
{
    const std::string key = "theme:" + Theme::current().iconTheme + "/" + name + "@" + std::to_string(size) + "x"
            + std::to_string(iconScale) + ":" + std::to_string(pixels);
    if (sk_sp<SkImage> image = cached(key))
        return image;
    const Resolved resolved = resolve(name, size, iconScale);
    if (resolved.path.empty())
        return nullptr;
    if (sk_sp<SkImage> dated = datedIcon(resolved, key, size, pixels))
        return dated;
    const bool isAbsApp = name.starts_with('/') && size >= 32 && !name.ends_with("-symbolic")
            && !name.ends_with(".icns");
    const bool appShape = resolved.appShape || isAbsApp;
    const bool normalize = resolved.normalize || isAbsApp;
    sk_sp<SkImage> image = rasterise(fittedDrawing(resolved.path, pixels), pixels, nullptr, resolved.plate,
                                     appShape, normalize);
    if (image)
        store(key, image);
    return image;
}

void IconLoader::preloadThemeIcons(const std::vector<std::string>& names, int size, double scale,
                                   std::function<void()> done)
{
    const int device = int(std::lround(size * scale));
    struct Pending
    {
        std::string key;
        std::string path;
        std::string plate;
        bool appShape = false;
        bool normalize = false;
        sk_sp<SkImage> image;
    };
    auto pending = std::make_shared<std::vector<Pending>>();
    for (const std::string& name : names) {
        const std::string key = "theme:" + Theme::current().iconTheme + "/" + name + "@" + std::to_string(size) + "x"
                + std::to_string(device);
        if (cached(key) || std::any_of(pending->begin(), pending->end(), [&key](const Pending& p) { return p.key == key; }))
            continue;
        // A file named by its path may sit on a mount whose reads hang; the
        // pool finds out whether it is there.
        if (name.starts_with('/')) {
            const bool isAppFile = size >= 32 && !name.ends_with("-symbolic") && !name.ends_with(".icns");
            pending->push_back({key, name, {}, isAppFile, isAppFile, nullptr});
            continue;
        }
        Resolved resolved = resolve(name, size, scale);
        // Text is drawn on this thread.
        if (datedIcon(resolved, key, size, device))
            continue;
        if (!resolved.path.empty())
            pending->push_back({key, std::move(resolved.path), std::move(resolved.plate), resolved.appShape,
                                resolved.normalize, nullptr});
    }
    if (pending->empty()) {
        if (done)
            done();
        return;
    }
    // One job per icon, so the pool's threads share them; the last one in
    // stores them all.
    auto remaining = std::make_shared<size_t>(pending->size());
    auto finished = std::make_shared<std::function<void()>>(std::move(done));
    for (size_t i = 0; i < pending->size(); ++i) {
        base::ThreadPool::global()
            .run([pending, i, device] {
                     Pending& entry = (*pending)[i];
                     entry.image = rasterise(entry.path, device, nullptr, entry.plate, entry.appShape, entry.normalize);
                 },
                 [this, pending, remaining, finished] {
                     if (--*remaining > 0)
                         return;
                     for (Pending& entry : *pending) {
                         if (entry.image && !cached(entry.key))
                             store(entry.key, std::move(entry.image));
                     }
                     if (*finished)
                         (*finished)();
                 })
            .detach();
    }
}

sk_sp<SkImage> IconLoader::themeIcon(const std::string& name, int size, double scale)
{
    const int device = int(std::lround(size * scale));
    const std::string key = "theme:" + Theme::current().iconTheme + "/" + name + "@" + std::to_string(size) + "x"
            + std::to_string(device);
    if (sk_sp<SkImage> image = cached(key))
        return image;
    const Resolved resolved = resolve(name, size, scale);
    if (resolved.path.empty())
        return nullptr;
    if (sk_sp<SkImage> dated = datedIcon(resolved, key, size, device))
        return dated;
    const bool isAbsApp = name.starts_with('/') && size >= 32 && !name.ends_with("-symbolic")
            && !name.ends_with(".icns");
    const bool appShape = resolved.appShape || isAbsApp;
    const bool normalize = resolved.normalize || isAbsApp;
    sk_sp<SkImage> image = rasterise(resolved.path, device, nullptr, resolved.plate, appShape, normalize);
    if (image)
        store(key, image);
    return image;
}

} // namespace cutefish::ui
