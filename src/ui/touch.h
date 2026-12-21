// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <memory>
#include <optional>

#include "base/timer.h"
#include "ui/view.h"

namespace cutefish::ui {

struct PopupPlacement;

class TouchSequence : public std::enable_shared_from_this<TouchSequence>
{
public:
    explicit TouchSequence(Window* window);

    void down(int32_t id, PointF point, uint32_t time);
    void move(int32_t id, PointF point, uint32_t time);
    void up(int32_t id, uint32_t time);
    void cancel();
    void removed(View* view);
    std::optional<PointF> center() const;
    static void menuOpened(Window* window, const PopupPlacement& placement);
    static void menuClosed(Window* window);

private:
    enum class State {
        Idle,
        Pending,
        Held,
        Menu,
        Dragging,
        Selecting,
        Scrolling,
        Pinching,
        Ignored,
    };

    void hold();
    void showMenu();
    static Window* menuAt(Window* window, PointF& point);
    bool trackMenu();
    void leaveMenu();
    void finishMenu(bool cancelled);
    void press(MouseButton button, int clicks);
    void release(MouseButton button, bool cancelled);
    void tap(uint32_t time);
    void scroll(PointF delta, uint32_t time);
    void stopScroll(uint32_t time, bool cancelled);
    void pinch(int32_t id, PointF point, uint32_t time);
    void updatePinch(PointF previous, uint32_t time);
    void finish(uint32_t time, bool cancelled);
    bool current() const;

    std::shared_ptr<Window*> m_owner;
    Window* m_window;
    base::Timer m_timer;
    State m_state = State::Idle;
    std::weak_ptr<Window*> m_menuRoot;
    std::weak_ptr<Window*> m_menuHover;
    TouchBehavior m_behavior = TouchBehavior::Automatic;
    View* m_target = nullptr;
    View* m_receiver = nullptr;
    PointF m_start;
    PointF m_point;
    int32_t m_secondId = -1;
    PointF m_second;
    double m_span = 0;
    uint32_t m_downTime = 0;
    PointF m_lastTap;
    uint32_t m_lastTapTime = 0;
    int m_taps = 0;
    bool m_braking = false;
    View* m_lastTapTarget = nullptr;
};

} // namespace cutefish::ui
