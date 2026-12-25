// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include "ui/color_provider.h"
#include "ui/header_button.h"
#include "ui/layout.h"
#include "ui/painter.h"
#include "ui/path.h"
#include "ui/scroll_bar.h"
#include "ui/status_item.h"
#include "ui/subsurface.h"
#include "ui/test_input.h"
#include "ui/theme.h"
#include "ui/window.h"
#include "ui/window_header.h"

using namespace cutefish::ui;

TEST(SubsurfaceTest, HeadlessWindowsHaveNone)
{
    Window window;
    window.resize({200, 100});
    window.setContentView(std::make_unique<View>());
    window.show();
    Subsurface subsurface(&window);
    EXPECT_FALSE(subsurface.isValid());
    subsurface.setGeometry({0, 0, 200, 100});
    EXPECT_EQ(subsurface.geometry(), (RectF{0, 0, 200, 100}));
    EXPECT_TRUE(subsurface.beginFrame().isEmpty());
    EXPECT_FALSE(subsurface.endFrame());
    EXPECT_FALSE(subsurface.waitForFrame(0));
    EXPECT_FALSE(subsurface.makeCurrent());
    subsurface.setStacking(Subsurface::Stacking::Above);
    subsurface.restack();
    subsurface.setBufferScale(2);
    EXPECT_TRUE(subsurface.beginFrame().isEmpty());
    EXPECT_FALSE(subsurface.isValid());
    EXPECT_EQ(Subsurface::waylandDisplay(), nullptr);
    // A frame of the window still renders.
    EXPECT_GT(window.grab().width(), 0);
}

TEST(WindowHintsTest, GlassAndShapeAreAcceptedEverywhere)
{
    Window window;
    window.resize({300, 200});
    window.setContentView(std::make_unique<View>());
    window.show();
    window.setBackgroundBlur({0, 0, 300, 200}, 0);
    Path shape;
    shape.addRoundedRect({10, 120, 280, 70}, 12, 12);
    shape.addRoundedRect({200, 10, 90, 100}, 12, 12);
    window.setBackgroundBlurShape(shape);
    GlassMaterial material;
    material.blurSigma = 40;
    material.displacement = 0;
    material.chroma = 0;
    material.saturation = 0.65;
    material.tintRed = 0.07;
    material.tintGreen = 0.07;
    material.tintBlue = 0.08;
    material.tintAlpha = 0.62;
    window.setBackgroundGlass(material);
    window.setBackgroundGlass(std::nullopt);
    window.setResizeAroundCenter(true);
    window.setRestoreId("main");
    window.setPlacementAnchor(PlacementAnchor{{700, 12, 0, 0}, PopupAnchor::Bottom, PopupAnchor::Bottom});
    window.setPlacementAnchor(std::nullopt);
    EXPECT_GT(window.grab().width(), 0);
}

// The close button's plate, sampled at its middle.
static Color closeGlyphColor(Window& window, double headerHeight)
{
    const Image image = window.grab();
    const int x = window_controls::onRight() ? image.width() - 20 : 20;
    const int y = int(headerHeight == 44 ? 9 + 13 : 7 + 13);
    return image.pixel(x, y);
}

TEST(WindowHintsTest, HeaderDarkModeTintsTheButtonsWhateverTheTheme)
{
    const bool wasDark = Theme::current().darkMode;
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* header = column->addChild<WindowHeader>(44);
    header->setButtonsCentered(true);
    header->setLayoutHints({.fillWidth = true});
    window.resize({300, 200});
    window.setBackgroundColor(Color::rgb(0x808080));
    window.setContentView(std::move(column));
    window.show();
    // The plates are coloured while active; the tint shows on the inactive grey ones.
    TestInput::configure(window, 300, 200, {});

    EXPECT_EQ(window.headerDarkMode(), wasDark);
    window.setHeaderDarkMode(true);
    EXPECT_TRUE(window.headerDarkMode());
    const Color dark = closeGlyphColor(window, 44);
    window.setHeaderDarkMode(false);
    EXPECT_FALSE(window.headerDarkMode());
    const Color light = closeGlyphColor(window, 44);
    // A lighter plate on the grey for a dark header, a darker one for a light one.
    EXPECT_GT(dark.r, 0x90);
    EXPECT_LT(light.r, 0x78);
    window.setHeaderDarkMode(std::nullopt);
    EXPECT_EQ(window.headerDarkMode(), wasDark);
}

TEST(WindowHintsTest, CenteredHeaderButtons)
{
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* header = column->addChild<WindowHeader>(44);
    header->setButtonsCentered(true);
    header->setLayoutHints({.fillWidth = true});
    window.resize({300, 200});
    window.setContentView(std::move(column));
    window.show();
    window.grab();
    // Three 22 px buttons, 6 apart, 9 px from the chosen edge and 11 px down.
    const std::string dump = window.layoutDump();
    const int left = window_controls::onRight() ? 213 : 9;
    EXPECT_NE(dump.find("logical " + std::to_string(left) + " 11 78 22"), std::string::npos) << dump;
    for (int x : {left, left + 28, left + 56})
        EXPECT_NE(dump.find("device " + std::to_string(x) + " 11 22 22"), std::string::npos) << dump;
}

TEST(WindowHintsTest, WindowControlPlatesHoverOneAtATime)
{
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* header = column->addChild<WindowHeader>(44);
    header->setButtonsCentered(true);
    header->setLayoutHints({.fillWidth = true});
    window.resize({300, 200});
    window.setContentView(std::move(column));
    window.show();
    // The close and minimize plates beside their glyphs.
    const bool right = window_controls::onRight();
    const int closeX = right ? 269 : 9;
    const int minimizeX = right ? 213 : 37;
    const auto plates = [&] {
        const Image image = window.grab();
        return std::pair{int(image.pixel(closeX + 4, 22).r), int(image.pixel(minimizeX + 4, 22).r)};
    };
    const auto [closeRest, minimizeRest] = plates();
    TestInput::movePointer(window, {double(minimizeX + 11), 22});
    const auto [close, minimize] = plates();
    EXPECT_EQ(close, closeRest);
    EXPECT_LT(minimize, minimizeRest - 4);
    // The gap next to minimize hovers neither plate.
    TestInput::movePointer(window, {right ? 238.0 : 34.0, 22});
    EXPECT_EQ(plates(), std::pair(closeRest, minimizeRest));
}

TEST(WindowHintsTest, ColoredWindowControlGlyphsShowAcrossTheWholeRow)
{
    const Theme saved = Theme::current();
    Theme theme = saved;
    theme.coloredWindowControls = true;
    Theme::setCurrent(theme);
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* header = column->addChild<WindowHeader>(44);
    header->setButtonsCentered(true);
    header->setLayoutHints({.fillWidth = true});
    window.resize({300, 200});
    window.setContentView(std::move(column));
    window.show();
    // Where the close and minimize glyphs ink: the close plate's middle, and
    // the minimize line, which sits a little above its plate's middle.
    const bool right = window_controls::onRight();
    const int closeX = right ? 280 : 20;
    const int minimizeX = right ? 234 : 43;
    const int maximizeX = right ? 257 : 66;
    const auto centres = [&] {
        const Image image = window.grab();
        return std::pair{int(image.pixel(closeX, 22).r), int(image.pixel(minimizeX, 21).r)};
    };
    const auto [closeRest, minimizeRest] = centres();
    // A gap in the row, over minimize, and over maximize.
    for (const double x : {right ? 245.5 : 31.5, double(minimizeX), double(maximizeX)}) {
        SCOPED_TRACE(x);
        TestInput::movePointer(window, {x, 22});
        const auto [close, minimize] = centres();
        EXPECT_LT(close, closeRest - 40);
        EXPECT_LT(minimize, minimizeRest - 40);
    }
    TestInput::movePointer(window, {200, 22});
    EXPECT_EQ(centres(), std::pair(closeRest, minimizeRest));
    Theme::setCurrent(saved);
}

TEST(WindowHintsTest, ScrollBarDarkModeOverridesTheTheme)
{
    Window window;
    window.resize({40, 200});
    window.setBackgroundColor(Color::rgb(0x000000));
    auto bar = std::make_unique<ScrollBar>(ScrollBar::Orientation::Vertical);
    ScrollBar* scrollBar = bar.get();
    window.setContentView(std::move(bar));
    window.show();
    scrollBar->setRange(100, 200, 0);
    scrollBar->setAlwaysShown(true);
    // Let the bar fade in.
    for (int frame = 0; frame < 120; ++frame)
        window.grab(uint64_t(frame) * 16666667 + 1000000000);
    scrollBar->setDarkMode(true);
    const Color dark = window.grab(5000000000).pixel(4, 40);
    scrollBar->setDarkMode(false);
    const Color light = window.grab(5000000000).pixel(4, 40);
    // The handle is opaque: the black background does not show through.
    EXPECT_EQ(dark.r, 0x8E);
    EXPECT_EQ(light.r, 0x99);
}

TEST(WindowHintsTest, ScrollBarThumbIsOpaque)
{
    for (bool dark : {false, true}) {
        const ColorProvider& colors = ColorProvider::forMode(dark);
        EXPECT_EQ(colors.get(ColorId::ScrollBarThumb).a, 255);
        EXPECT_EQ(colors.get(ColorId::ScrollBarThumbDragging).a, 255);
    }
}

TEST(WindowHintsTest, HeaderButtonGlyphColour)
{
    Window window;
    window.resize({32, 32});
    window.setBackgroundColor(Color::rgb(0xFFFFFF));
    auto button = std::make_unique<HeaderButton>("close");
    HeaderButton* close = button.get();
    window.setContentView(std::move(button));
    window.show();
    close->setGlyphColor(Color::rgb(0xFF0000));
    const Color red = window.grab().pixel(16, 16);
    EXPECT_GT(red.r, 0xC0);
    EXPECT_LT(red.g, 0x80);
    close->setGlyphColor(std::nullopt);
    const Color tint = window.grab().pixel(16, 16);
    EXPECT_LT(std::abs(int(tint.r) - int(tint.b)), 0x20);
}

namespace {

// Fills itself in a colour, where the item's artwork would be.
class Swatch final : public View
{
public:
    Color color {0, 0, 0, 255};

protected:
    void paint(Painter& painter) override { painter.fillRect(localRect(), color); }
};

} // namespace

// Headless, an item is a window of the size it asks for in a light bar; the
// highlight it asks for is the highlight it has.
TEST(StatusItemTest, HeadlessItemsDrawAtTheirSizeAndHighlightWhenAsked)
{
    EXPECT_FALSE(StatusItem::isSupported());
    StatusItem item;
    auto swatch = std::make_unique<Swatch>();
    Swatch* content = swatch.get();
    item.setContentView(std::move(swatch));
    item.setWidth(57.4);
    EXPECT_DOUBLE_EQ(57, item.width());
    EXPECT_GT(item.height(), 0);
    int highlights = 0;
    item.onHighlightChanged = [&] { ++highlights; };
    item.show();
    EXPECT_FALSE(item.darkAppearance());
    EXPECT_EQ((Color{0, 0, 0, 217}), item.foregroundColor());
    EXPECT_EQ(0, item.screenRect().width);

    content->color = item.foregroundColor();
    const Image image = item.window().grab();
    EXPECT_EQ(57, image.width());
    EXPECT_EQ(int(item.height()), image.height());
    EXPECT_EQ(217, image.pixel(28, image.height() / 2).a);

    item.setHighlighted(true);
    EXPECT_TRUE(item.isHighlighted());
    EXPECT_EQ(1, highlights);
    item.setHighlighted(false);
    EXPECT_FALSE(item.isHighlighted());

    // A popup hangs centred under the whole item and never flips above it.
    const PopupPlacement placement = item.popupPlacement(4);
    EXPECT_EQ((RectF{0, 0, 57, item.height()}), placement.anchorRect);
    EXPECT_EQ(PopupAnchor::Bottom, placement.anchor);
    EXPECT_EQ(PopupAnchor::Bottom, placement.gravity);
    EXPECT_EQ((PointF{0, 4}), placement.offset);
    EXPECT_FALSE(placement.flipY);
}
