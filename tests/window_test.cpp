// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/event_loop.h"
#include "base/file.h"
#include "base/paths.h"
#include "ui/application.h"
#include "ui/dialog_window.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/layout.h"
#include "ui/menu.h"
#include "ui/scroll_view.h"
#include "ui/test_input.h"
#include "ui/text_field.h"
#include "ui/theme.h"
#include "ui/toast.h"
#include "ui/window.h"
#include "ui/window_header.h"
#include "ui/window_tab_bar.h"

#include "test_views.h"

using namespace cutefish::ui;

static PointF maximizeCenter(const WindowHeader* header)
{
    const View* row = header->children().back().get();
    const View* maximize = row->children().back().get();
    const auto size = maximize->geometry().size();
    return maximize->mapToWindow({size.width / 2, size.height / 2});
}

TEST(WindowTest, HeaderDoubleClickTogglesMaximized)
{
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* header = column->addChild<WindowHeader>();
    header->setLayoutHints({.fillWidth = true});
    window.resize({400, 300});
    window.setContentView(std::move(column));
    window.show();
    window.grab();
    int changes = 0;
    window.onStatesChanged = [&changes] { ++changes; };

    TestInput::click(window, {250, 20});
    TestInput::click(window, {250, 20});
    EXPECT_TRUE(window.states().maximized);
    EXPECT_EQ(changes, 1);
    TestInput::click(window, maximizeCenter(header));
    EXPECT_FALSE(window.states().maximized);
}

TEST(WindowTest, TabBarTrackDoubleClickTogglesMaximized)
{
    Window window;
    auto header = std::make_unique<WindowHeader>();
    WindowTabBar* bar = header->setContent<WindowTabBar>();
    window.resize({900, 300});
    window.setContentView(std::move(header));
    window.show();
    bar->insertTab(0, "Tab");
    window.grab();
    const double blank = bar->geometry().right() - 10;
    ASSERT_LT(bar->geometry().x + bar->trackWidth(), blank);

    TestInput::click(window, {blank, 20});
    TestInput::click(window, {blank, 20});
    EXPECT_TRUE(window.states().maximized);
}

// A configure leaving the size to the window, once it is neither maximized,
// full screen nor tiled, brings back the size it had before.
TEST(WindowTest, UnconstrainedConfigureWithoutSizeRestoresTheNormalSize)
{
    for (const WindowStates constrained : {WindowStates{.maximized = true}, WindowStates{.fullScreen = true},
                                           WindowStates{.tiled = true}}) {
        Window window;
        window.setContentView(std::make_unique<View>());
        window.resize({400, 300});
        window.show();
        TestInput::configure(window, 0, 0, {});
        TestInput::configure(window, 1280, 760, constrained);
        EXPECT_EQ(window.size().width, 1280);
        TestInput::configure(window, 0, 0, {});
        EXPECT_EQ(window.size().width, 400);
        EXPECT_EQ(window.size().height, 300);
    }
}

// A size suggestion sent before the compositor saw the window's new limits
// (an activation right after the window resized itself) keeps the limits.
TEST(WindowTest, FloatingConfigureKeepsTheWindowsLimits)
{
    Window window;
    window.setContentView(std::make_unique<View>());
    window.resize({179, 254});
    window.setMinimumSize({179, 254});
    window.setMaximumSize({179, 254});
    window.show();
    TestInput::configure(window, 179, 254, {});
    window.resize({179, 309});
    window.setMinimumSize({179, 309});
    window.setMaximumSize({179, 309});
    TestInput::configure(window, 179, 254, {.activated = true});
    EXPECT_EQ(window.size().width, 179);
    EXPECT_EQ(window.size().height, 309);

    // Without limits the suggestion still sizes the window.
    window.setMinimumSize({});
    window.setMaximumSize({16777215, 16777215});
    TestInput::configure(window, 200, 260, {.activated = true});
    EXPECT_EQ(window.size().width, 200);
    EXPECT_EQ(window.size().height, 260);
}

// A maximum of 0 on an axis is no limit, as it is to the compositor.
TEST(WindowTest, FloatingConfigureTreatsAZeroMaximumAsNoLimit)
{
    Window window;
    window.setContentView(std::make_unique<View>());
    window.resize({300, 200});
    window.setMinimumSize({300, 200});
    window.setMaximumSize({0, 0});
    window.show();
    TestInput::configure(window, 900, 600, {});
    EXPECT_EQ(window.size().width, 900);
    EXPECT_EQ(window.size().height, 600);

    window.setMaximumSize({500, 0});
    TestInput::configure(window, 800, 700, {.activated = true});
    EXPECT_EQ(window.size().width, 500);
    EXPECT_EQ(window.size().height, 700);

    TestInput::configure(window, 100, 100, {.activated = true});
    EXPECT_EQ(window.size().width, 300);
    EXPECT_EQ(window.size().height, 200);
}

// The headless platform answers maximize and full screen with a configure
// leaving the size to the window: the state holds, and the size comes back.
TEST(WindowTest, HeadlessMaximizeKeepsTheStateAndTheSize)
{
    Window window;
    window.setContentView(std::make_unique<View>());
    window.resize({400, 300});
    window.show();
    window.grab();

    window.setMaximized(true);
    window.grab();
    EXPECT_TRUE(window.states().maximized);
    window.setFullScreen(true);
    EXPECT_TRUE(window.states().maximized);
    EXPECT_TRUE(window.states().fullScreen);
    window.setFullScreen(false);
    EXPECT_TRUE(window.states().maximized);
    EXPECT_FALSE(window.states().fullScreen);
    window.setMaximized(false);
    window.grab();
    EXPECT_FALSE(window.states().maximized);
    EXPECT_EQ(window.size().width, 400);
    EXPECT_EQ(window.size().height, 300);
}

// A held window presents nothing until the hold is released, or lapses.
TEST(WindowTest, HeldPresentationShowsNothingNew)
{
    Window window;
    window.setContentView(std::make_unique<View>());
    window.resize({40, 30});
    window.show();
    const uint64_t start = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
    EXPECT_FALSE(TestInput::presentFrame(window, start).isNull());
    window.holdPresentation();
    window.requestPaint();
    EXPECT_TRUE(TestInput::presentFrame(window, start + 16'000'000).isNull());
    window.releasePresentation();
    window.requestPaint();
    EXPECT_FALSE(TestInput::presentFrame(window, start + 32'000'000).isNull());
}

TEST(WindowTest, HeaderInsetsFollowTheControlsOnEitherSide)
{
    const Theme savedTheme = Theme::current();
    const bool savedSide = window_controls::onRight();
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* bar = column->addChild<WindowHeader>();
    bar->setLayoutHints({.fillWidth = true});
    View* content = bar->setContent<View>();
    window.resize({260, 160});
    window.setScale(1.25);
    window.setContentView(std::move(column));
    window.show();
    const View* row = bar->children().back().get();
    const auto& buttons = row->children();
    ASSERT_EQ(buttons.size(), 3u);
    for (bool right : {true, false}) {
        ASSERT_TRUE(window_controls::setOnRight(right));
        for (bool colored : {true, false}) {
            Theme theme = colored ? Theme::dark() : Theme::light();
            theme.coloredWindowControls = colored;
            Theme::setCurrent(theme);
            bar->setMinimizeVisible(true);
            window.grab();
            const double gap = colored ? 1 : 6;
            const double rowWidth = 66 + 2 * gap;
            EXPECT_EQ(row->geometry().x, right ? 260 - 9 - rowWidth : 9);
            EXPECT_EQ(buttons[0]->geometry().x, right ? 44 + 2 * gap : 0); // Close
            EXPECT_EQ(buttons[1]->geometry().x, right ? 0 : 22 + gap); // Minimize
            EXPECT_EQ(buttons[2]->geometry().x, right ? 22 + gap : 44 + 2 * gap); // Maximize
            const double inset = 9 + rowWidth + gap;
            EXPECT_EQ(bar->leadingInset(), right ? 0 : inset);
            EXPECT_EQ(bar->trailingInset(), right ? inset : 0);
            EXPECT_EQ(content->geometry(), (RectF{right ? 0 : inset, 0, 260 - inset, 40}));

            bar->setMinimizeVisible(false);
            window.grab();
            EXPECT_EQ(bar->leadingInset() + bar->trailingInset(), 9 + 44 + 2 * gap);
            bar->setContentUnderButtons(true);
            window.grab();
            EXPECT_EQ(content->geometry(), (RectF{0, 0, 260, 40}));
            bar->setContentUnderButtons(false);
        }
    }

    bar->setCloseOnly(true);
    int closes = 0;
    window.onCloseRequested = [&] { ++closes; };
    for (bool right : {true, false}) {
        ASSERT_TRUE(window_controls::setOnRight(right));
        window.grab();
        EXPECT_EQ(bar->leadingInset() + bar->trailingInset(), 38);
        TestInput::click(window, {right ? 239.0 : 21.0, 21});
    }
    EXPECT_EQ(closes, 2);

    TestInput::configure(window, 260, 160, {.fullScreen = true});
    window.grab();
    EXPECT_FALSE(row->isVisible());
    EXPECT_EQ(bar->leadingInset() + bar->trailingInset(), 0);
    TestInput::configure(window, 260, 160, {});
    window.grab();
    EXPECT_TRUE(row->isVisible());

    bar->setCloseVisible(false);
    window.grab();
    EXPECT_EQ(bar->leadingInset() + bar->trailingInset(), 0);
    EXPECT_EQ(content->geometry(), (RectF{0, 0, 260, 40}));
    // A replacement written by another process is picked up by open windows.
    bar->setCloseVisible(true);
    ASSERT_TRUE(cutefish::base::file::writeAtomically(
            cutefish::base::paths::cutefishConfig("window-controls"), "right\n"));
    Application::instance()->loop().dispatch();
    window.grab();
    EXPECT_EQ(bar->leadingInset(), 0);
    EXPECT_EQ(bar->trailingInset(), 38);
    Theme::setCurrent(savedTheme);
    EXPECT_TRUE(window_controls::setOnRight(savedSide));
}

// FishUI puts the buttons' row in a RowLayout cell after a start margin item:
// the row starts on a whole logical pixel, a half rounding up, while the
// buttons keep the fractional top margin. Plates sit 6 apart, colored dots 1.
TEST(WindowTest, HeaderButtonsStartOnAWholePixel)
{
    const Theme saved = Theme::current();
    for (const bool colored : {false, true})
    for (const auto& [margin, rowX] : {std::pair{4.0, 9.0}, std::pair{9.375, 14.0}, std::pair{8.6, 14.0},
                                       std::pair{8.5, 14.0}, std::pair{8.4, 13.0}}) {
        Theme theme = saved;
        theme.coloredWindowControls = colored;
        Theme::setCurrent(theme);
        const double spacing = colored ? 1 : 6;
        const double row = 3 * 22 + 2 * spacing;
        Window window;
        auto column = std::make_unique<Column>();
        WindowHeader* header = column->addChild<WindowHeader>(48);
        header->setLayoutHints({.fillWidth = true});
        View* content = header->setContent<View>();
        header->setButtonMargin(margin);
        window.resize({1100, 300});
        window.setContentView(std::move(column));
        window.show();
        window.grab();
        // The buttons sit in one row that is hovered as a whole.
        std::vector<const View*> rows;
        for (const auto& child : header->children()) {
            if (child.get() != content)
                rows.push_back(child.get());
        }
        ASSERT_EQ(rows.size(), 1u);
        std::vector<RectF> buttons;
        for (const auto& child : rows[0]->children())
            buttons.push_back(child->geometry());
        ASSERT_EQ(buttons.size(), 3u);
        SCOPED_TRACE(margin);
        SCOPED_TRACE(colored);
        const bool right = window_controls::onRight();
        EXPECT_EQ(rows[0]->geometry(), (RectF{right ? 1100 - rowX - row : rowX, margin + 5, row, 22}));
        EXPECT_EQ(buttons[right ? 1 : 0], (RectF{0, 0, 22, 22}));
        EXPECT_EQ(buttons[right ? 2 : 1].x, 22 + spacing);
        EXPECT_EQ(buttons[right ? 0 : 2].x, 44 + 2 * spacing);
        EXPECT_EQ(content->geometry().x, right ? 0 : rowX + row + spacing);
        EXPECT_EQ(content->geometry().width, 1100 - (rowX + row + spacing));
    }
    Theme::setCurrent(saved);
}

// A low bar's smaller plates; coloured dots keep the full size there.
TEST(WindowTest, ColoredHeaderButtonsKeepTheirSize)
{
    const Theme saved = Theme::current();
    for (const bool colored : {false, true}) {
        Theme theme = saved;
        theme.coloredWindowControls = colored;
        Theme::setCurrent(theme);
        const double size = colored ? 22 : 16;
        Window window;
        auto column = std::make_unique<Column>();
        WindowHeader* header = column->addChild<WindowHeader>(32);
        header->setLayoutHints({.fillWidth = true});
        header->setButtonMargin(0);
        header->setButtonsCentered(true);
        header->setButtonSize(16);
        window.resize({600, 200});
        window.setContentView(std::move(column));
        window.show();
        window.grab();
        const View* row = header->children().front().get();
        ASSERT_EQ(row->children().size(), 3u);
        SCOPED_TRACE(colored);
        EXPECT_EQ(row->geometry().y, std::floor((32 - size) / 2));
        for (const auto& button : row->children())
            EXPECT_EQ(button->geometry().size(), (SizeF{size, size}));
    }
    Theme::setCurrent(saved);
}

// As Qt's ShortcutOverride: a focused text field keeps plain and Shift keys
// and its editing sequences, and a window shortcut with Control, Alt or
// Super runs before it.
TEST(WindowTest, ModifiedShortcutsGoBeforeTextFields)
{
    Window window;
    auto column = std::make_unique<Column>();
    TextField* field = column->addChild<TextField>("text");
    window.resize({300, 100});
    window.setContentView(std::move(column));
    window.show();
    window.grab();
    TestInput::setKeyboardFocus(window, true);
    field->setFocus();
    int accepted = 0;
    field->onAccepted = [&accepted] { ++accepted; };
    std::vector<std::string> ran;
    window.addShortcut(ControlModifier, key::Return, [&ran] { ran.push_back("Ctrl+Return"); });
    window.addShortcut(ControlModifier, key::letter('a'), [&ran] { ran.push_back("Ctrl+A"); });
    window.addShortcut(NoModifier, key::Return, [&ran] { ran.push_back("Return"); });

    TestInput::typeKey(window, key::Return, ControlModifier);
    EXPECT_EQ(ran, std::vector<std::string>{"Ctrl+Return"});
    EXPECT_EQ(accepted, 0);
    TestInput::typeKey(window, key::letter('a'), ControlModifier);
    EXPECT_EQ(ran.size(), 1u);
    EXPECT_EQ(field->selectedText(), "text");
    TestInput::typeKey(window, key::Return);
    EXPECT_EQ(ran.size(), 1u);
    EXPECT_EQ(accepted, 1);
}

namespace {

// Takes presses, and counts the releases that land inside it.
class PressView : public View
{
public:
    bool acceptsPointer() const override { return true; }

    int presses = 0;
    int releasesInside = 0;
    int releasesOutside = 0;

protected:
    void pointerPress(const PointerEvent&) override { ++presses; }
    void pointerRelease(const PointerEvent& event) override
    {
        if (localRect().contains(event.position))
            ++releasesInside;
        else
            ++releasesOutside;
    }
};

// What the content of a header and the bar beside it hold.
class HeaderRow : public View
{
public:
    HeaderRow()
    {
        moving = addChild<PressView>();
        moving->setMovesWindow(true);
        still = addChild<PressView>();
    }

    PressView* moving;
    PressView* still;

protected:
    void layout() override
    {
        moving->setGeometry({0, 0, 100, 40});
        still->setGeometry({100, 0, 100, 40});
    }
};

} // namespace

static void dragBy(Window& window, PointF from, PointF delta)
{
    TestInput::movePointer(window, from);
    TestInput::press(window, from);
    TestInput::movePointer(window, {from.x + delta.x, from.y + delta.y});
    TestInput::release(window, {from.x + delta.x, from.y + delta.y});
}

TEST(WindowTest, HeaderDragFromViewsInItMovesTheWindow)
{
    Window window;
    auto column = std::make_unique<Column>();
    WindowHeader* header = column->addChild<WindowHeader>();
    header->setLayoutHints({.fillWidth = true});
    HeaderRow* row = header->setContent<HeaderRow>();
    PressView* outside = column->addChild<PressView>();
    outside->setMovesWindow(true);
    outside->setLayoutHints({.fillWidth = true, .fillHeight = true});
    window.resize({400, 300});
    window.setContentView(std::move(column));
    window.show();
    window.grab();
    const PointF maximizeButton = maximizeCenter(header);

    // The header itself moves at once.
    const PointF blank = row->mapToWindow({225, 20});
    TestInput::movePointer(window, blank);
    TestInput::press(window, blank);
    TestInput::release(window, blank);
    EXPECT_EQ(TestInput::moveRequests(window), 1);

    // A wobble within the drag distance is still a click.
    dragBy(window, maximizeButton, {5, 5});
    EXPECT_TRUE(window.states().maximized);
    EXPECT_EQ(TestInput::moveRequests(window), 1);

    // Further, the window moves, maximized or not, and nothing is clicked.
    dragBy(window, maximizeButton, {0, 20});
    EXPECT_EQ(TestInput::moveRequests(window), 2);
    EXPECT_TRUE(window.states().maximized);

    dragBy(window, row->moving->mapToWindow({60, 20}), {30, 0});
    EXPECT_EQ(TestInput::moveRequests(window), 3);
    EXPECT_EQ(row->moving->presses, 1);
    EXPECT_EQ(row->moving->releasesInside, 0);
    EXPECT_EQ(row->moving->releasesOutside, 1);

    // A view that keeps its drags, and one outside the header, move nothing.
    dragBy(window, row->still->mapToWindow({50, 20}), {30, 0});
    EXPECT_EQ(row->still->releasesInside, 1);
    dragBy(window, {200, 150}, {30, 0});
    EXPECT_EQ(outside->releasesInside, 1);
    EXPECT_EQ(TestInput::moveRequests(window), 3);

    // Nor does anything while full screen.
    window.setFullScreen(true);
    window.grab();
    dragBy(window, row->moving->mapToWindow({40, 20}), {30, 0});
    EXPECT_EQ(TestInput::moveRequests(window), 3);
    EXPECT_EQ(row->moving->releasesInside, 1);
}

TEST(WindowTest, ConfirmDialogAnswersOnce)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    ConfirmDialog dialog(&parent, "Remove the file?", "It cannot be brought back.");
    dialog.setDestructive(true);
    int accepted = 0;
    int rejected = 0;
    dialog.onAccepted = [&accepted] { ++accepted; };
    dialog.onRejected = [&rejected] { ++rejected; };
    dialog.show();
    Window* window = dialog.window();
    ASSERT_NE(window, nullptr);
    window->grab();
    EXPECT_EQ(window->size().width, AlertView::kWidth);
    // A destructive dialog starts on Cancel; Escape cancels too.
    TestInput::setKeyboardFocus(*window, true);
    TestInput::typeKey(*window, key::Escape);
    EXPECT_EQ(rejected, 1);
    EXPECT_EQ(accepted, 0);
}

// A confirmation: Return confirms even while a destructive dialog's Cancel has
// the focus; Space presses the focused button.
TEST(WindowTest, ConfirmDialogReturnConfirms)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    for (const bool space : {false, true}) {
        ConfirmDialog dialog(&parent, "Remove the file?", "It cannot be brought back.");
        dialog.setDestructive(true);
        int accepted = 0;
        int rejected = 0;
        dialog.onAccepted = [&accepted] { ++accepted; };
        dialog.onRejected = [&rejected] { ++rejected; };
        dialog.show();
        Window* window = dialog.window();
        window->grab();
        TestInput::setKeyboardFocus(*window, true);
        TestInput::typeKey(*window, space ? key::Space : key::Return);
        EXPECT_EQ(accepted, space ? 0 : 1);
        EXPECT_EQ(rejected, space ? 1 : 0);
    }
}

TEST(WindowTest, ConfirmDialogTextChangesWhileShown)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    ConfirmDialog dialog(&parent, "Pairing");
    dialog.show();
    Window* window = dialog.window();
    window->grab();
    const double height = window->size().height;
    dialog.setText("Confirm that the code 123456 shows on the other device.");
    window->grab();
    EXPECT_GT(window->size().height, height);
    dialog.setTitle("Pairing with the keyboard");
    const auto* alert = static_cast<const AlertView*>(window->contentView()->children().front().get());
    EXPECT_EQ(alert->title()->text(), "Pairing with the keyboard");
    dialog.setText({});
    window->grab();
    EXPECT_EQ(window->size().height, height);
}

// The alert's metrics: the title 19 from the top, the text 9 under the
// title's two spare pixels, the buttons 14 under the text's and 16 from the
// edges, side by side while both texts fit and stacked otherwise.
TEST(WindowTest, AlertViewLaysOutAsAnAlert)
{
    Window window;
    auto view = std::make_unique<AlertView>();
    AlertView* alert = view.get();
    window.setContentView(std::move(view));
    alert->title()->setText("Quit?");
    alert->setText("All sessions end.");
    alert->cancel()->setText("Cancel");
    alert->confirm()->setText("Quit");
    window.resize({AlertView::kWidth, 0});
    window.setFitsContentHeight(true);
    window.show();
    window.grab();
    const double height = 19 + 16 + 2 + 9 + 16 + 2 + 14 + 28 + 16;
    EXPECT_EQ(window.size().height, height);
    EXPECT_EQ(alert->title()->geometry(), (RectF{22, 19, 216, 16}));
    EXPECT_EQ(alert->text()->geometry(), (RectF{22, 46, 216, 16}));
    EXPECT_EQ(alert->cancel()->geometry(), (RectF{16, 78, 110, 28}));
    EXPECT_EQ(alert->confirm()->geometry(), (RectF{134, 78, 110, 28}));

    alert->confirm()->setText("Close Every Window and Quit");
    window.resize({AlertView::kWidth, 0});
    window.grab();
    EXPECT_EQ(window.size().height, height + 28 + 8);
    EXPECT_EQ(alert->confirm()->geometry(), (RectF{16, 78, 228, 28}));
    EXPECT_EQ(alert->cancel()->geometry(), (RectF{16, 114, 228, 28}));
}

TEST(WindowTest, DialogTakesTheHeightOfItsContent)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    DialogWindow dialog(&parent, "Details", 320);
    auto column = std::make_unique<Column>();
    column->addChild<View>()->setLayoutHints({.preferredHeight = 100});
    dialog.setContentView(std::move(column));
    dialog.show();
    // A 42-pixel title bar with the close control, the content under it,
    // 16 below it.
    EXPECT_EQ(dialog.window()->size().height, 42 + 100 + 16);
    EXPECT_EQ(dialog.window()->size().width, 320);
}

TEST(WindowTest, DialogWithoutControlsKeepsTheTallerHeader)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    DialogWindow dialog(&parent, "Details", 320);
    dialog.setCloseVisible(false);
    auto column = std::make_unique<Column>();
    column->addChild<View>()->setLayoutHints({.preferredHeight = 100});
    dialog.setContentView(std::move(column));
    dialog.show();
    EXPECT_EQ(dialog.window()->size().height, 44 + 100 + 16);
}

TEST(WindowTest, DialogOfAFixedHeightGivesTheRestToItsContent)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    DialogWindow dialog(&parent, "Details", 320);
    auto column = std::make_unique<Column>();
    View* content = column.get();
    column->addChild<View>()->setLayoutHints({.preferredHeight = 100});
    dialog.setContentView(std::move(column));
    dialog.setHeight(400);
    dialog.show();
    dialog.window()->grab();
    EXPECT_EQ(dialog.window()->size().height, 400);
    EXPECT_EQ(content->geometry().y, 42);
    EXPECT_EQ(content->geometry().height, 400 - 42 - 16);

    dialog.setCloseVisible(false);
    dialog.window()->grab();
    EXPECT_EQ(dialog.window()->size().height, 400);
    EXPECT_EQ(content->geometry().y, 44);
    EXPECT_EQ(content->geometry().height, 400 - 44 - 16);
}

TEST(WindowTest, EdgeToEdgeDialogContentReachesTheSidesAndBottom)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    DialogWindow dialog(&parent, "Details", 320);
    auto column = std::make_unique<Column>();
    View* content = column.get();
    column->addChild<View>()->setLayoutHints({.preferredHeight = 100});
    dialog.setContentView(std::move(column));
    dialog.setEdgeToEdge(true);
    dialog.show();
    dialog.window()->grab();
    EXPECT_EQ(dialog.window()->size().height, 42 + 100);
    EXPECT_EQ(content->geometry(), RectF(0, 42, 320, 100));

    dialog.setHeight(400);
    dialog.window()->grab();
    EXPECT_EQ(content->geometry(), RectF(0, 42, 320, 400 - 42));

    dialog.setEdgeToEdge(false);
    dialog.window()->grab();
    EXPECT_EQ(content->geometry(), RectF(16, 42, 320 - 32, 400 - 42 - 16));
}

// The bar of an edge-to-edge scroll view runs at the window's right edge and
// takes presses and the wheel there.
TEST(WindowTest, EdgeToEdgeDialogScrollBarTakesThePointerAtTheEdge)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();

    DialogWindow dialog(&parent, "Details", 320);
    auto* scroll = dialog.setContent<ScrollView>();
    scroll->setVerticalBarPolicy(ScrollView::BarPolicy::AlwaysOn);
    scroll->setContent<test::Box>(SizeF{320, 2000});
    dialog.setEdgeToEdge(true);
    dialog.setHeight(400);
    dialog.show();
    Window& window = *dialog.window();
    window.grab();
    ASSERT_EQ(scroll->scrollPosition().y, 0);

    // A press on the track under the handle turns a page.
    TestInput::press(window, {319, 380});
    TestInput::release(window, {319, 380});
    window.grab();
    EXPECT_GT(scroll->scrollPosition().y, 0);

    const double paged = scroll->scrollPosition().y;
    TestInput::scroll(window, {319, 200}, {.deltaY = 40, .value120Y = 120});
    window.grab();
    EXPECT_GT(scroll->scrollPosition().y, paged);
}

TEST(WindowTest, ThemeChangesReachLabels)
{
    Window window;
    auto label = std::make_unique<Label>("Theme");
    label->setFontSize(30);
    window.resize({100, 50});
    window.setContentView(std::move(label));
    window.show();

    const auto darkest = [](const Image& image) {
        int value = 255;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x)
                value = std::min(value, int(image.pixel(x, y).g));
        }
        return value;
    };
    const Theme original = Theme::current();
    EXPECT_LT(darkest(window.grab()), 100);
    Theme::setCurrent(Theme::dark());
    // White text on the dark background: nothing dark but the background.
    EXPECT_EQ(darkest(window.grab()), Theme::dark().background.g);
    Theme::setCurrent(original);
}

TEST(WindowTest, ThemeChangeIsAnnounced)
{
    const Theme original = Theme::current();
    int announced = 0;
    bool darkWhenAnnounced = false;
    cutefish::base::Subscription subscription = Theme::changed().connect([&] {
        ++announced;
        darkWhenAnnounced = Theme::current().darkMode;
    });
    Theme::setCurrent(Theme::dark());
    EXPECT_EQ(announced, 1);
    EXPECT_TRUE(darkWhenAnnounced);
    subscription.reset();
    Theme::setCurrent(original);
    EXPECT_EQ(announced, 1);
}

TEST(WindowTest, DialogKeepsItsMarginAtEveryScale)
{
    Window parent;
    parent.resize({760, 720});
    parent.setContentView(std::make_unique<View>());
    parent.setScale(1.5);
    parent.show();

    ConfirmDialog dialog(&parent, "Move the file to the trash?", "It can be put back from the trash later.");
    dialog.show();
    Window* window = dialog.window();
    EXPECT_EQ(window->scale(), 1.5);
    // Text lines are taller at 150%; the window grows instead of the margin shrinking.
    for (const double scale : {1.5, 1.0, 1.25}) {
        window->setScale(scale);
        window->grab();
        const auto* alert = static_cast<const AlertView*>(window->contentView()->children().front().get());
        const double margin = window->size().height - alert->confirm()->geometry().bottom();
        EXPECT_GE(margin, 16) << scale;
        EXPECT_LT(margin, 17) << scale;
    }
}

TEST(WindowTest, DialogFitsTextLinesAtFractionalScale)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.setScale(1.5);
    parent.show();

    DialogWindow dialog(&parent, "Network details", 360);
    auto column = std::make_unique<Column>();
    column->setSpacing(8);
    for (const char* line : {"Address 192.168.1.20", "Gateway 192.168.1.1", "DNS 1.1.1.1"})
        column->addChild<Label>(line);
    View* content = column.get();
    dialog.setContentView(std::move(column));
    dialog.show();
    Window* window = dialog.window();
    window->grab();
    const double bottom = content->geometry().y + content->children().back()->geometry().bottom();
    EXPECT_GE(window->size().height - bottom, 16);
    EXPECT_LT(window->size().height - bottom, 17);
}

// A tool tip is a whole number of pixels wide; its text keeps one gap to both
// sides, whatever the rounding leaves over.
TEST(WindowTest, ToolTipCentresItsText)
{
    for (const double scale : {1.0, 1.5}) {
        Window window;
        window.resize({400, 200});
        window.setContentView(std::make_unique<View>());
        View* target = window.contentView()->addChild<View>();
        target->setGeometry({180, 120, 40, 40});
        window.setScale(scale);
        window.show();
        for (const char* text : {"Close", "Wi-Fi", "Capture Selected Window", "Record Selected Portion"}) {
            window.pinToolTip(target, target->localRect(), text);
            const View* tip = TestInput::toolTip(window);
            ASSERT_NE(tip, nullptr);
            const auto* label = static_cast<const Label*>(tip->children().front().get());
            const RectF box = label->geometry();
            SCOPED_TRACE(std::string(text) + " at " + std::to_string(scale));
            EXPECT_EQ(1u, label->lineCount());
            EXPECT_DOUBLE_EQ(label->sizeHint().width, box.width);
            EXPECT_NEAR(box.x * scale, (tip->geometry().width - box.right()) * scale, 0.5);
            window.unpinToolTip(target);
        }
    }
}

// Moving off a view with a tool tip onto one without hides the tip at once,
// as moving onto another view with one or out of the window does.
TEST(WindowTest, ToolTipHidesWhenThePointerLeavesItsView)
{
    Window window;
    window.resize({400, 200});
    window.setContentView(std::make_unique<View>());
    View* target = window.contentView()->addChild<View>();
    target->setGeometry({180, 120, 40, 40});
    target->setToolTip("Stop");
    window.show();
    window.grab();
    TestInput::movePointer(window, {200, 140});
    cutefish::base::EventLoop& loop = Application::instance()->loop();
    loop.startTimer(std::chrono::milliseconds(800), false, [&loop] { loop.quit(); });
    loop.run();
    ASSERT_NE(TestInput::toolTip(window), nullptr);

    TestInput::movePointer(window, {60, 60});
    EXPECT_EQ(TestInput::toolTip(window), nullptr);
}

// A label in no window, given a window's text layout mode, measures as the
// same label drawn in that window.
TEST(WindowTest, LabelMeasuredOutsideTheWindowMatchesItsDrawnWidth)
{
    for (const bool hinted : {true, false}) {
        for (const double scale : {1.0, 1.5}) {
            Window window;
            window.resize({600, 200});
            window.setContentView(std::make_unique<View>());
            window.setScale(scale);
            window.setHintedTextLayout(hinted);
            window.show();
            for (const char* text : {"Close", "Wi-Fi", "Capture Selected Window", "Record Selected Portion"}) {
                Label* drawn = window.contentView()->addChild<Label>(text);
                drawn->setGeometry({0, 0, 600, 40});
                window.grab();
                Label measure(text);
                const SizeF unset = measure.sizeHint();
                measure.setTextLayoutMode(window.textLayoutMode());
                SCOPED_TRACE(std::string(text) + " at " + std::to_string(scale) + (hinted ? " hinted" : ""));
                EXPECT_EQ(drawn->sizeHint(), measure.sizeHint());
                // Out of any window, without a mode: scale 1, hinted.
                if (scale == 1.0 && hinted)
                    EXPECT_EQ(drawn->sizeHint(), unset);
                window.contentView()->takeChild(drawn);
            }
        }
    }
}

TEST(WindowTest, DialogShowsItsParentsMainMenu)
{
    Window parent;
    Window dialog;
    dialog.setTransientParent(&parent, true);
    EXPECT_EQ(dialog.mainMenu(), nullptr);

    Menu parentMenu;
    parent.setMainMenu(&parentMenu);
    EXPECT_EQ(dialog.mainMenu(), &parentMenu);

    Menu dialogMenu;
    dialog.setMainMenu(&dialogMenu);
    EXPECT_EQ(dialog.mainMenu(), &dialogMenu);
    dialog.setMainMenu(nullptr);
    EXPECT_EQ(dialog.mainMenu(), &parentMenu);

    dialog.setTransientParent(nullptr, false);
    EXPECT_EQ(dialog.mainMenu(), nullptr);
}

// A window closed by another's activation handler hears nothing more.
TEST(WindowTest, WindowClosedByAnActivationHandlerIsNotUpdated)
{
    Window parent;
    parent.resize({200, 100});
    parent.show();
    auto dialog = std::make_unique<Window>();
    dialog->setTransientParent(&parent, false);
    dialog->resize({100, 50});
    dialog->show();
    TestInput::configure(parent, 200, 100, {});
    TestInput::configure(*dialog, 100, 50, {});
    int dialogUpdates = 0;
    dialog->onActiveChanged = [&dialogUpdates] { ++dialogUpdates; };
    parent.onActiveChanged = [&dialog] { dialog.reset(); };

    TestInput::configure(parent, 200, 100, {.activated = true});
    EXPECT_TRUE(parent.isActive());
    EXPECT_EQ(dialog, nullptr);
    EXPECT_EQ(dialogUpdates, 0);
}

// A window closed by its own states handler is not touched by the configure
// that called it.
TEST(WindowTest, WindowClosedByItsStatesHandlerEndsTheConfigure)
{
    auto window = std::make_unique<Window>();
    window->resize({200, 100});
    window->show();
    window->onStatesChanged = [&window] { window.reset(); };

    TestInput::configure(*window, 200, 100, {.maximized = true});
    EXPECT_EQ(window, nullptr);
}

// A window stays active while its dialog has the focus.
TEST(WindowTest, ParentStaysActiveWhileItsDialogIsFocused)
{
    Window parent;
    parent.resize({200, 100});
    parent.show();
    Window dialog;
    dialog.setTransientParent(&parent, true);
    dialog.resize({100, 50});
    dialog.show();
    Window other;
    other.resize({100, 50});
    other.show();

    // Headless windows show activated.
    TestInput::configure(dialog, 100, 50, {});
    TestInput::configure(other, 100, 50, {});
    TestInput::configure(parent, 200, 100, {.activated = true});
    EXPECT_TRUE(parent.isActive());
    EXPECT_TRUE(dialog.isActive());
    EXPECT_FALSE(other.isActive());

    TestInput::configure(parent, 200, 100, {});
    TestInput::configure(dialog, 100, 50, {.activated = true});
    EXPECT_TRUE(parent.isActive());
    EXPECT_TRUE(dialog.isActive());

    TestInput::configure(dialog, 100, 50, {});
    TestInput::configure(other, 100, 50, {.activated = true});
    EXPECT_FALSE(parent.isActive());
    EXPECT_FALSE(dialog.isActive());
    EXPECT_TRUE(other.isActive());
}

// A toast: over the content at the bottom centre once faded in.
TEST(WindowTest, ToastShowsOverTheContent)
{
    Window window;
    window.resize({400, 300});
    window.setContentView(std::make_unique<View>());
    window.show();
    window.grab();
    const Image before = window.grab(1'000'000'000);

    Toast toast(&window);
    toast.show("Saved");
    window.grab(1'000'000'000 + 500'000'000);
    const Image shown = window.grab(1'000'000'000 + 600'000'000);
    int changed = 0;
    for (int y = 0; y < 300; ++y) {
        for (int x = 0; x < 400; ++x) {
            if (shown.pixel(x, y).argb() != before.pixel(x, y).argb()) {
                ++changed;
                // Only near the bottom, centred.
                EXPECT_GT(y, 200);
            }
        }
    }
    EXPECT_GT(changed, 0);
}

TEST(WindowTest, ConfirmDialogClosesFromItsCornerOnlyWithoutCancel)
{
    Window parent;
    parent.resize({400, 300});
    parent.setContentView(std::make_unique<View>());
    parent.show();
    for (const bool cancel : {true, false}) {
        ConfirmDialog dialog(&parent, "Close the window?");
        dialog.setCancelVisible(cancel);
        bool rejected = false;
        dialog.onRejected = [&] { rejected = true; };
        dialog.show();
        Window* window = dialog.window();
        window->grab();
        // The close button is in the corner on the chosen side.
        const double x = window_controls::onRight() ? window->size().width - 24 : 24;
        TestInput::click(*window, {x, 24});
        EXPECT_EQ(rejected, !cancel);
    }
}

namespace {

class ResizingView : public View
{
public:
    Window* target = nullptr;
    SizeF size;
    bool resized = false;

protected:
    void layout() override
    {
        if (!target || resized)
            return;
        resized = true;
        target->resize(size);
    }
};

} // namespace

TEST(WindowTest, ResizeFromLayoutLaysTheContentOutAtTheNewSize)
{
    Window window;
    auto view = std::make_unique<ResizingView>();
    ResizingView* content = view.get();
    content->target = &window;
    content->size = {300, 200};
    window.resize({480, 144});
    window.setContentView(std::move(view));
    window.show();
    window.grab();

    EXPECT_EQ(window.size().width, 300);
    EXPECT_EQ(window.size().height, 200);
    EXPECT_EQ(content->geometry().width, 300);
    EXPECT_EQ(content->geometry().height, 200);
}

TEST(WindowTest, PrepareFrameHandlerRunsBeforeTheFrameLaysOut)
{
    Window window;
    auto root = std::make_unique<View>();
    View* child = root->addChild<View>();
    window.resize({200, 100});
    window.setContentView(std::move(root));
    window.show();
    window.grab();

    int prepared = 0;
    window.setPrepareFrameHandler([&] {
        ++prepared;
        child->setGeometry({10, 10, 50, 20});
    });
    child->requestPaint();
    TestInput::presentFrame(window, 2000000000);
    EXPECT_EQ(prepared, 1);
    EXPECT_EQ(child->geometry().width, 50);
}
