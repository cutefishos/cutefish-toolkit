// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <vector>

#include "base/event_loop.h"
#include "test_views.h"
#include "ui/application.h"
#include "ui/layout.h"
#include "ui/menu.h"
#include "ui/scroll_view.h"
#include "ui/scroller.h"
#include "ui/slider.h"
#include "ui/test_input.h"
#include "ui/text_field.h"
#include "ui/window.h"

using namespace cutefish::ui;

namespace {

double now;

class TouchTest : public testing::Test
{
protected:
    void SetUp() override
    {
        now = 1000;
        Scroller::setClock([] { return now; });
        window.resize({300, 300});
    }

    void TearDown() override { Scroller::setClock(nullptr); }

    void show(std::unique_ptr<View> content)
    {
        window.setContentView(std::move(content));
        window.show();
        frame(1000);
    }

    void frame(uint32_t time)
    {
        now = time + Scroller::resampleLatency;
        window.grab(uint64_t(now * 1e6));
    }

    void move(PointF position, uint32_t time)
    {
        now = time;
        TestInput::touchMotion(window, 1, position, time);
        frame(time);
    }

    Window window;
};

class Item : public test::Box
{
public:
    Item()
        : Box({300, 2000})
    {
    }

    bool acceptsPointer() const override { return true; }

    void pointerPress(const PointerEvent& event) override { presses.push_back(event); }
    void pointerMove(const PointerEvent& event) override { moves.push_back(event); }
    void pointerRelease(const PointerEvent& event) override
    {
        releases.push_back(event);
        insideAtRelease = window()->pointerInside();
    }

    std::vector<PointerEvent> presses;
    std::vector<PointerEvent> moves;
    std::vector<PointerEvent> releases;
    bool insideAtRelease = false;
};

TEST_F(TouchTest, TapToleratesJitterAndCountsNearbyTaps)
{
    auto item = std::make_unique<Item>();
    Item* target = item.get();
    show(std::move(item));
    TestInput::touchDown(window, 1, {100, 100}, 1000);
    move({103, 104}, 1016);
    EXPECT_TRUE(target->presses.empty());
    TestInput::touchUp(window, 1, 1060);
    TestInput::touchDown(window, 2, {110, 105}, 1100);
    TestInput::touchUp(window, 2, 1150);
    ASSERT_EQ(target->presses.size(), 2u);
    EXPECT_EQ(target->presses[0].device, PointerDevice::TouchScreen);
    EXPECT_EQ(target->presses[0].clickCount, 1);
    EXPECT_EQ(target->presses[1].clickCount, 2);
    EXPECT_FALSE(window.pointerInside());
    TestInput::click(window, {110, 105});
    EXPECT_EQ(target->presses.back().clickCount, 1);
    EXPECT_EQ(target->presses.back().device, PointerDevice::TouchPad);
}

TEST_F(TouchTest, AClientThatDoesItsOwnHitTestingGetsTheContactLocation)
{
    class Client : public Item
    {
    public:
        Client() { setTracksHover(true); }
        void hoverMove(const PointerEvent& event) override { location = event.position; }
        bool scroll(const ScrollEvent& event) override
        {
            if (!event.stop)
                scrollAt = location;
            return true;
        }
        bool gesture(const GestureEvent& event) override
        {
            if (event.type == GestureEvent::Type::PinchBegin)
                pinchAt = location;
            return true;
        }
        PointF location;
        PointF scrollAt;
        PointF pinchAt;
    };
    auto client = std::make_unique<Client>();
    Client* target = client.get();
    show(std::move(client));
    TestInput::movePointer(window, {10, 10});
    TestInput::touchDown(window, 1, {160, 80}, 1000);
    move({160, 60}, 1020);
    EXPECT_EQ(target->scrollAt, PointF(160, 80));
    TestInput::touchDown(window, 2, {240, 80}, 1040);
    EXPECT_EQ(target->pinchAt, PointF(200, 70));
    TestInput::touchUp(window, 2, 1080);
    TestInput::touchUp(window, 1, 1100);
    EXPECT_TRUE(target->presses.empty());
    EXPECT_FALSE(window.pointerInside());
}

TEST_F(TouchTest, WindowBackgroundCanDragWhileChildSwipesStayUnpressed)
{
    auto root = std::make_unique<Item>();
    Item* background = root.get();
    auto* child = root->addChild<Item>();
    child->setGeometry({0, 0, 60, 60});
    show(std::move(root));
    TestInput::touchDown(window, 1, {30, 30}, 1000);
    move({35, 90}, 1030);
    TestInput::touchUp(window, 1, 1100);
    EXPECT_TRUE(child->presses.empty());
    EXPECT_TRUE(background->presses.empty());
    TestInput::touchDown(window, 1, {120, 120}, 1200);
    move({180, 120}, 1230);
    ASSERT_EQ(background->moves.size(), 1u);
    EXPECT_EQ(background->moves.front().position, PointF(180, 120));
    TestInput::touchUp(window, 1, 1300);
}

TEST_F(TouchTest, SwipeOverAnItemScrollsAndCoastsWithoutSelectingIt)
{
    auto content = std::make_unique<ScrollView>();
    ScrollView* scroll = content.get();
    Item* item = scroll->setContent<Item>();
    item->setTouchBehavior(TouchBehavior::HoldToDrag);
    show(std::move(content));
    scroll->setScrollPosition({0, 500});
    TestInput::touchDown(window, 1, {120, 200}, 1000);
    for (int i = 1; i <= 6; ++i)
        move({120, 200.0 - 20 * i}, 1000 + 16 * i);
    EXPECT_EQ(scroll->scrollPosition().y, 620);
    TestInput::touchUp(window, 1, 1100);
    frame(1250);
    EXPECT_GT(scroll->scrollPosition().y, 620);
    TestInput::touchDown(window, 1, {10, 20}, 1260);
    const double stopped = scroll->scrollPosition().y;
    frame(1400);
    EXPECT_EQ(scroll->scrollPosition().y, stopped);
    TestInput::touchUp(window, 1, 1400);
    EXPECT_TRUE(item->presses.empty());
    EXPECT_TRUE(item->releases.empty());
}

TEST_F(TouchTest, ARejectedPinchKeepsScrollingTheOriginalPane)
{
    auto root = std::make_unique<View>();
    auto* left = root->addChild<ScrollView>();
    auto* right = root->addChild<ScrollView>();
    left->setGeometry({0, 0, 150, 300});
    right->setGeometry({150, 0, 150, 300});
    left->setContent<Item>();
    right->setContent<Item>();
    show(std::move(root));

    TestInput::touchDown(window, 1, {100, 240}, 1000);
    move({100, 210}, 1016);
    move({180, 180}, 1032);
    const double before = left->scrollPosition().y;
    EXPECT_GT(before, 0);
    TestInput::touchDown(window, 2, {240, 180}, 1040);
    move({180, 150}, 1048);
    TestInput::touchUp(window, 2, 1050);
    move({180, 120}, 1064);
    EXPECT_EQ(left->scrollPosition().y, before + 60);
    EXPECT_EQ(right->scrollPosition().y, 0);
    TestInput::touchUp(window, 1, 1070);
}

TEST_F(TouchTest, ADraggableItemOpensItsMenuBeforeReleaseAndCanStillDrag)
{
    auto content = std::make_unique<ScrollView>();
    Item* item = content->setContent<Item>();
    item->setTouchBehavior(TouchBehavior::HoldToDrag);
    show(std::move(content));
    TestInput::touchDown(window, 1, {80, 80}, 1000);
    move({81, 80}, 1510);
    ASSERT_EQ(item->presses.size(), 1u);
    ASSERT_EQ(item->releases.size(), 1u);
    EXPECT_EQ(item->presses[0].button, MouseButton::Right);
    EXPECT_EQ(item->releases[0].button, MouseButton::Right);
    TestInput::touchUp(window, 1, 1600);
    EXPECT_EQ(item->presses.size(), 1u);

    TestInput::touchDown(window, 1, {100, 100}, 2000);
    move({100, 50}, 2600);
    ASSERT_EQ(item->presses.size(), 2u);
    EXPECT_EQ(item->presses.back().button, MouseButton::Left);
    EXPECT_EQ(item->presses.back().position.y, 100);
    ASSERT_EQ(item->moves.size(), 1u);
    EXPECT_EQ(item->moves[0].position.y, 50);
    TestInput::touchUp(window, 1, 2650);
    EXPECT_EQ(item->releases.size(), 2u);
}

TEST_F(TouchTest, AHoldCanSlideStraightIntoTheMenuOrAwayToDrag)
{
    class Source : public Item
    {
    public:
        void pointerPress(const PointerEvent& event) override
        {
            Item::pointerPress(event);
            if (event.button == MouseButton::Right)
                menu.popup(window(), mapToWindow(event.position));
        }

        Menu menu;
    };
    auto source = std::make_unique<Source>();
    Source* item = source.get();
    item->setTouchBehavior(TouchBehavior::HoldToDrag);
    int chosen = 0;
    item->menu.addItem("First", [&] { chosen = 1; });
    item->menu.addItem("Second", [&] { chosen = 2; });
    show(std::move(source));

    TestInput::touchDown(window, 1, {60, 100}, 1000);
    move({61, 100}, 1500);
    ASSERT_TRUE(item->menu.isOpen());
    item->menu.window()->grab();
    move({63, 109}, 1530);
    EXPECT_TRUE(item->menu.isOpen());
    EXPECT_TRUE(item->moves.empty());
    move({100, 118}, 1550);
    move({100, 144}, 1570);
    EXPECT_EQ(chosen, 0);
    TestInput::touchUp(window, 1, 1600);
    EXPECT_EQ(chosen, 2);
    EXPECT_FALSE(item->menu.isOpen());
    EXPECT_TRUE(item->moves.empty());

    TestInput::touchDown(window, 1, {60, 100}, 2000);
    move({60, 101}, 2500);
    ASSERT_TRUE(item->menu.isOpen());
    item->menu.window()->grab();
    move({63, 109}, 2520);
    EXPECT_TRUE(item->menu.isOpen());
    EXPECT_TRUE(item->moves.empty());
    move({20, 60}, 2540);
    EXPECT_FALSE(item->menu.isOpen());
    ASSERT_EQ(item->moves.size(), 1u);
    EXPECT_EQ(item->presses.back().button, MouseButton::Left);
    TestInput::touchUp(window, 1, 2600);
    EXPECT_EQ(chosen, 2);
}

TEST_F(TouchTest, SlidingAlongTheMenuMarginExtendsTheWordSelection)
{
    auto field = std::make_unique<TextField>("hello there world");
    auto* text = field.get();
    show(std::move(field));
    TestInput::setKeyboardFocus(window, true);
    TestInput::touchDown(window, 1, {20, 15}, 1000);
    move({20, 15}, 1520);
    EXPECT_EQ(text->selectedText(), "hello");
    Window* popup = Application::instance()->windows().back();
    ASSERT_EQ(popup->parentWindow(), &window);
    popup->grab();
    move({30, 15}, 1540);
    move({150, 15}, 1560);
    EXPECT_EQ(text->selectedText(), "hello there world");
    TestInput::touchUp(window, 1, 1580);
    EXPECT_EQ(text->selectedText(), "hello there world");
}

TEST_F(TouchTest, HoldingTextShowsTheSelectionMenuWhileTheFingerIsStillDown)
{
    auto item = std::make_unique<Item>();
    Item* target = item.get();
    target->setTouchBehavior(TouchBehavior::SelectText);
    show(std::move(item));
    TestInput::touchDown(window, 1, {40, 80}, 1000);
    move({41, 80}, 1510);
    ASSERT_EQ(target->presses.size(), 2u);
    EXPECT_EQ(target->presses[0].clickCount, 2);
    EXPECT_EQ(target->presses[1].button, MouseButton::Right);
    TestInput::touchUp(window, 1, 1550);
    EXPECT_EQ(target->presses.size(), 2u);
}

TEST_F(TouchTest, HoldingTextSelectsAWordThenExtendsIt)
{
    auto item = std::make_unique<Item>();
    Item* target = item.get();
    target->setTouchBehavior(TouchBehavior::SelectText);
    show(std::move(item));
    TestInput::touchDown(window, 1, {40, 80}, 1000);
    move({80, 80}, 1600);
    ASSERT_EQ(target->presses.size(), 1u);
    EXPECT_EQ(target->presses[0].clickCount, 2);
    ASSERT_EQ(target->moves.size(), 1u);
    TestInput::touchUp(window, 1, 1700);
    ASSERT_EQ(target->presses.size(), 2u);
    EXPECT_EQ(target->presses[1].button, MouseButton::Right);
    EXPECT_EQ(target->presses[1].position.x, 80);
}

TEST_F(TouchTest, CancellingADirectDragLeavesBeforeReleaseWithoutJumping)
{
    auto item = std::make_unique<Item>();
    Item* target = item.get();
    target->setTouchBehavior(TouchBehavior::Drag);
    show(std::move(item));
    TestInput::touchDown(window, 1, {40, 80}, 1000);
    move({80, 80}, 1050);
    TestInput::touchCancel(window);
    ASSERT_EQ(target->releases.size(), 1u);
    EXPECT_EQ(target->releases.back().position, PointF(80, 80));
    EXPECT_FALSE(target->insideAtRelease);
    TestInput::touchDown(window, 2, {60, 80}, 2000);
    TestInput::touchUp(window, 2, 2050);
    EXPECT_TRUE(target->insideAtRelease);
}

TEST_F(TouchTest, LongPressDoesNotRequireMotion)
{
    auto item = std::make_unique<Item>();
    Item* target = item.get();
    show(std::move(item));
    TestInput::touchDown(window, 1, {90, 90});
    auto& loop = Application::instance()->loop();
    loop.startTimer(std::chrono::milliseconds(600), false, [&loop] { loop.quit(); });
    loop.run();
    ASSERT_EQ(target->presses.size(), 1u);
    EXPECT_EQ(target->presses.front().button, MouseButton::Right);
    TestInput::touchUp(window, 1);
    EXPECT_EQ(target->releases.size(), 1u);
}

TEST_F(TouchTest, RemovingAnItemOrUsingTheMouseCancelsAPendingTap)
{
    show(std::make_unique<Item>());
    TestInput::touchDown(window, 1, {90, 90}, 1000);
    auto replacement = std::make_unique<Item>();
    Item* target = replacement.get();
    window.setContentView(std::move(replacement));
    frame(1010);
    TestInput::touchUp(window, 1, 1600);
    EXPECT_TRUE(target->presses.empty());
    TestInput::touchDown(window, 1, {90, 90}, 2000);
    TestInput::click(window, {60, 60});
    TestInput::touchUp(window, 1, 2600);
    ASSERT_EQ(target->presses.size(), 1u);
    EXPECT_EQ(target->presses.front().device, PointerDevice::TouchPad);
}

TEST_F(TouchTest, SliderLetsVerticalDragsScrollItsPage)
{
    auto content = std::make_unique<ScrollView>();
    ScrollView* scroll = content.get();
    auto* column = scroll->setContent<Column>();
    auto* slider = column->addChild<Slider>();
    slider->setLayoutHints({.fillWidth = true, .preferredHeight = 60});
    slider->setRange(0, 100);
    slider->setValue(25);
    column->addChild<test::Box>(SizeF{300, 1200});
    show(std::move(content));
    TestInput::touchDown(window, 1, {160, 30}, 1000);
    move({162, 10}, 1016);
    EXPECT_EQ(scroll->scrollPosition().y, 20);
    EXPECT_EQ(slider->value(), 25);
    TestInput::touchCancel(window);
    frame(1200);
    EXPECT_EQ(scroll->scrollPosition().y, 20);
    scroll->setScrollPosition({});
    frame(1300);
    TestInput::touchDown(window, 1, {80, 30}, 1300);
    move({235, 32}, 1316);
    TestInput::touchUp(window, 1, 1320);
    EXPECT_GT(slider->value(), 70);
    EXPECT_EQ(scroll->scrollPosition().y, 0);
}

TEST_F(TouchTest, PerpendicularSwipesUseDifferentNestedViews)
{
    auto outer = std::make_unique<ScrollView>();
    ScrollView* page = outer.get();
    auto* column = outer->setContent<Column>();
    auto* inner = column->addChild<ScrollView>();
    inner->setLayoutHints({.fillWidth = true, .preferredHeight = 300});
    inner->setScrollDirections(true, false);
    inner->setContent<test::Box>(SizeF{2000, 300});
    column->addChild<test::Box>(SizeF{300, 1700});
    show(std::move(outer));

    TestInput::touchDown(window, 1, {120, 100}, 1000);
    move({120, 70}, 1016);
    TestInput::touchUp(window, 1, 1030);
    EXPECT_EQ(page->scrollPosition().y, 30);
    EXPECT_EQ(inner->scrollPosition().x, 0);
    TestInput::touchDown(window, 1, {120, 100}, 1100);
    move({90, 100}, 1116);
    TestInput::touchUp(window, 1, 1130);
    EXPECT_EQ(inner->scrollPosition().x, 30);
    EXPECT_EQ(page->scrollPosition().y, 30);
}

} // namespace
