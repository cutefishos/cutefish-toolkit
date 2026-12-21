// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/touch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include "ui/frame_client.h"
#include "ui/platform_window.h"
#include "ui/scroll_view.h"
#include "ui/window.h"

namespace cutefish::ui {

namespace {

constexpr double dragDistance = 8;
constexpr double doubleTapDistance = 20;
constexpr uint32_t doubleTapTime = 400;
constexpr uint32_t holdTime = 500;

double distance(PointF a, PointF b)
{
    return std::hypot(a.x - b.x, a.y - b.y);
}

uint32_t clockTime(uint32_t time)
{
    using namespace std::chrono;
    return time ? time : uint32_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

bool windowBackground(Window* window, View* target)
{
    return target && target == window->contentView() && !window->isPopup()
            && !target->children().empty() && target->touchBehavior() == TouchBehavior::Automatic;
}

} // namespace

TouchSequence::TouchSequence(Window* window)
    : m_owner(window->m_self)
    , m_window(window)
{
    m_timer.setSingleShot(true);
    m_timer.onTimeout = [this] {
        auto alive = shared_from_this();
        hold();
    };
}

bool TouchSequence::current() const
{
    return *m_owner && m_state != State::Idle;
}

void TouchSequence::removed(View* view)
{
    if (m_lastTapTarget && view->contains(m_lastTapTarget)) {
        m_lastTapTarget = nullptr;
        m_taps = 0;
    }
    if (m_target && view->contains(m_target)) {
        m_target = nullptr;
        if (m_state == State::Pending || m_state == State::Held) {
            m_timer.stop();
            m_state = State::Ignored;
        }
    }
    if (m_receiver && view->contains(m_receiver)) {
        m_receiver = nullptr;
        m_state = State::Ignored;
    }
}

void TouchSequence::down(int32_t id, PointF point, uint32_t time)
{
    if (m_state != State::Idle) {
        if (id != m_window->m_touchId && (m_state == State::Pending || m_state == State::Scrolling))
            pinch(id, point, time);
        return;
    }
    if (m_window->m_pressed || !m_window->m_contentView || m_window->blockedByModal())
        return;

    m_window->m_touchId = id;
    m_state = State::Pending;
    m_start = m_point = point;
    m_downTime = time;
    m_braking = false;
    for (View* view = m_window->viewAt(point, false); view; view = view->parent()) {
        const auto* scroll = dynamic_cast<ScrollView*>(view);
        if (scroll && scroll->moving()) {
            m_braking = true;
            break;
        }
    }
    m_target = m_window->viewAt(point, true);
    m_behavior = m_target ? m_target->touchBehavior() : TouchBehavior::Automatic;
    if (windowBackground(m_window, m_target))
        m_behavior = TouchBehavior::HoldToDrag;
    m_window->hideToolTip();
    m_window->interruptFrameClients(int(FrameClient::Interruption::Input));
    if (current() && !m_braking && m_target && m_behavior != TouchBehavior::Drag
        && m_behavior != TouchBehavior::HorizontalDrag)
        m_timer.start(std::chrono::milliseconds(holdTime));
}

void TouchSequence::hold()
{
    if (m_state != State::Pending || !m_target || m_window->blockedByModal())
        return;
    m_timer.stop();
    m_taps = 0;
    if (m_behavior == TouchBehavior::HoldToDrag) {
        m_state = State::Held;
    } else if (m_behavior == TouchBehavior::SelectText) {
        m_state = State::Selecting;
        press(MouseButton::Left, 2);
    } else {
        m_state = State::Ignored;
        press(MouseButton::Right, 1);
        if (current())
            release(MouseButton::Right, false);
    }
}

void TouchSequence::press(MouseButton button, int clicks)
{
    if (m_window->blockedByModal() || m_window->viewAt(m_start, true) != m_target)
        return;
    m_window->m_pointerDevice = PointerDevice::TouchScreen;
    m_window->handlePointerEnter(m_start.x, m_start.y);
    if (current() && m_window->viewAt(m_start, true) == m_target)
        m_window->handlePointerButton(button, true, m_window->m_modifiers, clicks);
}

void TouchSequence::release(MouseButton button, bool cancelled)
{
    if (!m_window->m_pressed || m_window->m_pointerDevice != PointerDevice::TouchScreen)
        return;
    if (cancelled) {
        // A canceled contact leaves before release, keeping direct controls at their last value.
        m_window->m_pointerInside = false;
        if (m_behavior == TouchBehavior::HoldToDrag)
            m_window->m_pointer = {-1e9, -1e9};
    }
    m_window->handlePointerButton(button, false, m_window->m_modifiers);
}

void TouchSequence::tap(uint32_t time)
{
    const uint32_t now = clockTime(time);
    if (m_lastTapTarget != m_target || now - m_lastTapTime > doubleTapTime
        || distance(m_start, m_lastTap) > doubleTapDistance)
        m_taps = 0;
    m_lastTapTarget = m_target;
    m_lastTapTime = now;
    m_lastTap = m_start;
    ++m_taps;
    press(MouseButton::Left, m_taps);
    if (current())
        release(MouseButton::Left, false);
}

void TouchSequence::scroll(PointF delta, uint32_t time)
{
    const ScrollEvent event{.deltaX = delta.x, .deltaY = delta.y, .precise = true, .time = time};
    if (m_state == State::Scrolling) {
        m_receiver->scroll(event);
        return;
    }

    m_state = State::Ignored;
    m_window->interruptFrameClients(int(FrameClient::Interruption::ScrollBegan));
    if (!current())
        return;
    // Clients with their own hit testing use the pointer location for precise scrolls.
    m_window->m_pointerDevice = PointerDevice::TouchScreen;
    m_window->handlePointerEnter(m_start.x, m_start.y);
    if (!current())
        return;
    for (View* view = m_window->viewAt(m_start, false); view; view = view->parent()) {
        if (!view->isEnabled())
            continue;
        m_receiver = view;
        const bool accepted = view->scroll(event);
        if (!current() || !m_receiver)
            return;
        if (accepted) {
            m_target = view;
            m_state = State::Scrolling;
            return;
        }
        m_receiver = nullptr;
    }
    if (windowBackground(m_window, m_target)) {
        m_state = State::Dragging;
        press(MouseButton::Left, 1);
        if (current() && m_window->m_pressed)
            m_window->handlePointerMotion(m_point.x, m_point.y);
    }
}

void TouchSequence::stopScroll(uint32_t time, bool cancelled)
{
    View* receiver = std::exchange(m_receiver, nullptr);
    m_state = State::Ignored;
    receiver->scroll({.precise = true, .stop = true, .time = time});
    if (current() && cancelled)
        m_window->interruptFrameClients(int(FrameClient::Interruption::Input));
}

void TouchSequence::move(int32_t id, PointF point, uint32_t time)
{
    if (m_state == State::Idle)
        return;
    if (m_state == State::Pinching) {
        const PointF previous = *center();
        if (id == m_window->m_touchId)
            m_point = point;
        else if (id == m_secondId)
            m_second = point;
        else
            return;
        updatePinch(previous, time);
        return;
    }
    if (id != m_window->m_touchId)
        return;

    const PointF previous = m_point;
    m_point = point;
    if (m_state == State::Scrolling) {
        scroll(previous - point, time);
        return;
    }
    if (m_state == State::Pending || m_state == State::Held) {
        if (m_timer.isActive() && m_downTime && time && time - m_downTime >= holdTime)
            hold();
        if (!current() || distance(m_start, point) < dragDistance)
            return;
        m_timer.stop();
        m_taps = 0;
        const PointF delta = m_start - point;
        if (m_state == State::Pending && m_behavior != TouchBehavior::Drag
            && !(m_behavior == TouchBehavior::HorizontalDrag && std::abs(delta.x) > std::abs(delta.y))) {
            scroll(delta, time);
            return;
        }
        if (m_state == State::Pending || m_state == State::Held) {
            m_state = State::Dragging;
            press(MouseButton::Left, 1);
        }
    }
    if (current() && (m_state == State::Dragging || m_state == State::Selecting) && m_window->m_pressed)
        m_window->handlePointerMotion(point.x, point.y);
}

std::optional<PointF> TouchSequence::center() const
{
    if (m_state == State::Pinching)
        return (m_point + m_second) / 2;
    return std::nullopt;
}

void TouchSequence::pinch(int32_t id, PointF point, uint32_t time)
{
    const double span = distance(m_point, point);
    if (span < 1)
        return;
    const State previous = m_state;
    const bool scrolling = previous == State::Scrolling;
    const PointF midpoint = (m_point + point) / 2;
    m_window->m_pointerDevice = PointerDevice::TouchScreen;
    m_window->handlePointerEnter(midpoint.x, midpoint.y);
    if (!current() || m_state != previous)
        return;
    View* first = m_window->viewAt(m_point, false);
    View* second = m_window->viewAt(point, false);
    for (View* view = scrolling ? m_target : first; view; view = view->parent()) {
        if (!view->isEnabled() || !view->contains(first) || !view->contains(second))
            continue;
        m_secondId = id;
        m_second = point;
        m_span = span;
        m_state = State::Pinching;
        m_receiver = view;
        const bool accepted = view->gesture({.type = GestureEvent::Type::PinchBegin, .fingers = 2, .time = time});
        if (!current() || !m_receiver)
            return;
        if (accepted) {
            m_timer.stop();
            m_taps = 0;
            // Keep a pan captured until a common ancestor accepts both contacts.
            if (scrolling && m_target) {
                m_target->scroll({.precise = true, .stop = true, .time = time});
                if (current())
                    m_window->interruptFrameClients(int(FrameClient::Interruption::Input));
            }
            return;
        }
        m_receiver = scrolling ? m_target : nullptr;
        m_state = previous;
        m_secondId = -1;
        if (scrolling && !m_receiver) {
            m_state = State::Ignored;
            return;
        }
    }
    if (scrolling)
        m_window->handlePointerEnter(m_start.x, m_start.y);
}

void TouchSequence::updatePinch(PointF previous, uint32_t time)
{
    const double scale = std::max(1.0, distance(m_point, m_second)) / m_span;
    m_receiver->gesture({.type = GestureEvent::Type::PinchUpdate, .fingers = 2,
                         .delta = *center() - previous, .scale = scale, .time = time});
}

void TouchSequence::up(int32_t id, uint32_t time)
{
    if (m_state == State::Idle || (id != m_window->m_touchId && id != m_secondId))
        return;
    if (m_timer.isActive() && m_downTime && time && time - m_downTime >= holdTime)
        hold();
    if (current())
        finish(time, m_window->blockedByModal() || (m_braking && m_state == State::Pending));
}

void TouchSequence::cancel()
{
    m_taps = 0;
    if (current())
        finish(0, true);
}

void TouchSequence::finish(uint32_t time, bool cancelled)
{
    m_timer.stop();
    const State state = m_state;
    m_state = State::Ignored;
    if (cancelled)
        m_taps = 0;
    if (state == State::Scrolling) {
        stopScroll(time, cancelled);
    } else if (state == State::Pinching) {
        View* receiver = std::exchange(m_receiver, nullptr);
        receiver->gesture({.type = GestureEvent::Type::PinchEnd, .fingers = 2,
                           .cancelled = cancelled, .time = time});
    } else if (state == State::Dragging || state == State::Selecting) {
        release(MouseButton::Left, cancelled);
        if (current() && !cancelled && state == State::Selecting && m_target) {
            m_start = m_point;
            press(MouseButton::Right, 1);
            if (current())
                release(MouseButton::Right, false);
        }
    } else if (!cancelled && state == State::Pending) {
        tap(time);
    } else if (!cancelled && state == State::Held) {
        press(MouseButton::Right, 1);
        if (current())
            release(MouseButton::Right, false);
    }
    if (!current())
        return;
    m_state = State::Idle;
    m_target = nullptr;
    m_receiver = nullptr;
    m_secondId = -1;
    m_window->m_touchId = -1;
    if (m_window->m_pointerDevice == PointerDevice::TouchScreen) {
        m_window->handlePointerLeave();
        if (*m_owner)
            m_window->m_pointerDevice = PointerDevice::TouchPad;
    }
}

std::optional<PointF> Window::touchCenter() const
{
    return m_platform->touch ? m_platform->touch->center() : std::nullopt;
}

void Window::handleTouchDown(int32_t id, double x, double y, uint32_t time)
{
    if (!m_platform->touch)
        m_platform->touch = std::make_shared<TouchSequence>(this);
    auto touch = m_platform->touch;
    touch->down(id, {x, y}, time);
}

void Window::handleTouchMotion(int32_t id, double x, double y, uint32_t time)
{
    if (auto touch = m_platform->touch)
        touch->move(id, {x, y}, time);
}

void Window::handleTouchUp(int32_t id, uint32_t time)
{
    if (auto touch = m_platform->touch)
        touch->up(id, time);
}

void Window::handleTouchCancel()
{
    if (auto touch = m_platform->touch)
        touch->cancel();
}

} // namespace cutefish::ui
