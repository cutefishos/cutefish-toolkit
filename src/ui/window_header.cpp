// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/window_header.h"

#include <algorithm>
#include <cmath>
#include <functional>

#include "ui/application.h"
#include "ui/header_button.h"
#include "ui/theme.h"
#include "ui/window.h"
#include "ui/window_controls.h"

namespace cutefish::ui {

static constexpr double kButton = window_controls::kButton;
// The controls sit in the 32-pixel slot the apps centre their margins on.
static constexpr double kSlot = 32;

namespace {

// Holds the controls, so the pointer over any of them or the gaps between
// them hovers the row as one.
class ControlsZone final : public View
{
public:
    ControlsZone()
    {
        setTracksHover(true);
    }

    std::function<void(bool)> onHoverChanged;
    double trailingInset = 0;

protected:
    void hoverChanged() override
    {
        if (onHoverChanged)
            onHoverChanged(isHovered());
    }
};

// Restore while the window is maximized, maximize otherwise.
class MaximizeButton final : public HeaderButton
{
public:
    MaximizeButton()
        : HeaderButton("maximize", kButton)
    {
    }

protected:
    std::string currentArtwork() const override
    {
        const Window* window = this->window();
        return window && window->states().maximized ? "restore" : "maximize";
    }
};

} // namespace

WindowHeader::WindowHeader(double height)
    : m_height(height)
    , m_zone(addChild<ControlsZone>())
    , m_close(m_zone->addChild<HeaderButton>("close", kButton))
    , m_minimize(m_zone->addChild<HeaderButton>("minimize", kButton))
    , m_maximize(m_zone->addChild<MaximizeButton>())
{
    setTouchBehavior(TouchBehavior::Drag);
    for (HeaderButton* button : {m_close, m_minimize, m_maximize})
        button->setWindowControl(true);
    static_cast<ControlsZone*>(m_zone)->onHoverChanged = [this](bool hovered) {
        for (HeaderButton* control : {m_close, m_minimize, m_maximize})
            control->setGroupHovered(hovered);
    };
    m_minimize->onClicked = [this] {
        if (Window* window = this->window())
            window->minimize();
    };
    m_maximize->onClicked = [this] {
        if (Window* window = this->window())
            window->setMaximized(!window->states().maximized);
    };
    m_close->onClicked = [this] {
        Window* window = this->window();
        if (window && window->onCloseRequested)
            window->onCloseRequested();
        else if (window && !window->isPopup())
            Application::instance()->quit();
    };
}

void WindowHeader::setContentView(std::unique_ptr<View> view)
{
    if (m_content)
        takeChild(m_content);
    m_content = view.get();
    addChild(std::move(view));
    // Under the buttons.
    raiseChild(m_zone);
}

void WindowHeader::setMinimizeVisible(bool visible)
{
    m_minimize->setVisible(visible);
}

void WindowHeader::setMaximizeVisible(bool visible)
{
    m_maximize->setVisible(visible);
}

void WindowHeader::setMinimizeEnabled(bool enabled)
{
    m_minimize->setEnabled(enabled);
}

void WindowHeader::setMaximizeEnabled(bool enabled)
{
    m_maximize->setEnabled(enabled);
}

void WindowHeader::setCloseVisible(bool visible)
{
    m_close->setVisible(visible);
}

void WindowHeader::setCloseOnly(bool closeOnly)
{
    if (closeOnly == m_closeOnly)
        return;
    m_closeOnly = closeOnly;
    m_close->setArtwork(closeOnly ? "dialog-close" : "close");
    m_minimize->setVisible(!closeOnly);
    m_maximize->setVisible(!closeOnly);
    m_maximize->setEnabled(!closeOnly);
    requestLayout();
}

void WindowHeader::setContentUnderButtons(bool under)
{
    if (under == m_contentUnderButtons)
        return;
    m_contentUnderButtons = under;
    requestLayout();
}

void WindowHeader::setButtonMargin(double margin)
{
    if (margin == m_buttonMargin)
        return;
    m_buttonMargin = margin;
    requestLayout();
}

void WindowHeader::setButtonsCentered(bool centered)
{
    if (centered == m_buttonsCentered)
        return;
    m_buttonsCentered = centered;
    requestLayout();
}

void WindowHeader::setButtonSize(double size)
{
    if (size == m_buttonSize)
        return;
    m_buttonSize = size;
    requestLayout();
}

double WindowHeader::buttonsTop() const
{
    return m_zone->geometry().y;
}

double WindowHeader::trailingInset() const
{
    return static_cast<const ControlsZone*>(m_zone)->trailingInset;
}

void WindowHeader::layout()
{
    const bool colored = Theme::current().coloredWindowControls;
    const bool right = window_controls::onRight();
    const Window* owner = window();
    const bool fullScreen = owner && owner->states().fullScreen;
    const double width = geometry().width;
    const double height = geometry().height;
    // Coloured dots and dialog controls keep one size in every window.
    const double size = m_closeOnly || colored ? kButton : m_buttonSize;
    const double slotInset = (kSlot - size) / 2;
    const double margin = m_closeOnly ? window_controls::kDialogCloseInset
                                      : std::max(0.0, std::round(m_buttonMargin) + slotInset);
    const double top = m_closeOnly ? window_controls::kDialogCloseInset
                                   : m_buttonsCentered ? std::floor((height - size) / 2)
                                                       : m_buttonMargin + slotInset;
    const double spacing = colored && !m_closeOnly ? window_controls::kColoredSpacing
                                                   : window_controls::kSpacing;
    HeaderButton* order[] = {right ? m_minimize : m_close, right ? m_maximize : m_minimize,
                             right ? m_close : m_maximize};
    double rowWidth = 0;
    for (HeaderButton* button : order) {
        if (!button->isVisible())
            continue;
        if (rowWidth > 0)
            rowWidth += spacing;
        button->setGeometry({rowWidth, 0, size, size});
        rowWidth += size;
    }
    const bool hasControls = rowWidth > 0 && !fullScreen;
    const double rowX = right ? std::max(0.0, width - margin - rowWidth) : margin;
    const RectF zoneGeometry{rowX, top, rowWidth, size};
    const double reserved = hasControls
            ? std::clamp((right ? width - rowX : rowX + rowWidth) + spacing, 0.0, width)
            : 0;
    auto* zone = static_cast<ControlsZone*>(m_zone);
    const double leftInset = right ? 0 : reserved;
    const double rightInset = right ? reserved : 0;
    const bool controlsMoved = leftInset != m_leadingInset || rightInset != zone->trailingInset
            || top != zone->geometry().y;
    m_leadingInset = leftInset;
    zone->trailingInset = rightInset;
    zone->setGeometry(zoneGeometry);
    zone->setVisible(hasControls);

    if (m_content) {
        m_content->setGeometry(m_contentUnderButtons ? RectF{0, 0, width, height}
                                                      : RectF{leftInset, 0, width - reserved, height});
        // The child's layout can depend on the insets even at the same size.
        if (controlsMoved)
            m_content->requestLayout();
    }
}

void WindowHeader::pointerPress(const PointerEvent& event)
{
    Window* window = this->window();
    if (!window || event.button != MouseButton::Left || window->states().fullScreen)
        return;
    if (event.clickCount == 2) {
        toggleMaximized();
        return;
    }
    window->startMove();
}

void WindowHeader::toggleMaximized()
{
    Window* window = this->window();
    if (!window || window->states().fullScreen || !m_maximize->isEnabled())
        return;
    window->setMaximized(!window->states().maximized);
}

} // namespace cutefish::ui
