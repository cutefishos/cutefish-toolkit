// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <memory>
#include <utility>

#include "ui/view.h"
#include "ui/window_controls.h"

namespace cutefish::ui {

class HeaderButton;

// A window header: a bar that moves the window, toggles maximize on a
// double click, and holds the window buttons on the user's chosen side,
// with room for a title or tools beside them.
class WindowHeader : public View
{
public:
    explicit WindowHeader(double height = 40);

    // Fills the bar between the reserved insets.
    void setContentView(std::unique_ptr<View> view);
    template<typename T, typename... Args>
    T* setContent(Args&&... args)
    {
        auto view = std::make_unique<T>(std::forward<Args>(args)...);
        T* content = view.get();
        setContentView(std::move(view));
        return content;
    }
    View* contentView() const { return m_content; }

    void setMinimizeVisible(bool visible);
    void setMaximizeVisible(bool visible);
    // Off, the minimize button shows disabled.
    void setMinimizeEnabled(bool enabled);
    // Off, the maximize button shows disabled and a double click on the bar
    // does nothing, for windows of a fixed size.
    void setMaximizeEnabled(bool enabled);
    void setCloseVisible(bool visible);
    // A double click on the bar: maximizes or restores the window unless
    // maximize is off, for content that takes the bar's presses.
    void toggleMaximized();
    // A dialog's controls: the close button alone, a round plate always
    // showing its cross, in the window's corner whatever the margin.
    void setCloseOnly(bool closeOnly);
    // From the top and the start, 4 by default and 8 in dialogs.
    void setButtonMargin(double margin);
    // The buttons centred in the bar's height, with no top margin, keeping the
    // start margin.
    void setButtonsCentered(bool centered);
    // The controls' side, window_controls::kButton by default, for bars too
    // low for full-size controls. Coloured controls keep the full size.
    void setButtonSize(double size);

    // The content spans the whole bar and lies under the buttons, for windows
    // whose sidebar runs beneath them.
    void setContentUnderButtons(bool under);
    // Reserved space on the physical left and right, as of the last layout.
    // These include the gap after the controls and are zero on an empty side.
    double leadingInset() const { return m_leadingInset; }
    double trailingInset() const;
    // The buttons' top edge, as of the last layout, for content that lines up
    // with them.
    double buttonsTop() const;

    SizeF sizeHint() const override { return {0, m_height}; }
    bool acceptsPointer() const override { return true; }

protected:
    void layout() override;
    void pointerPress(const PointerEvent& event) override;

private:
    double m_height;
    double m_buttonMargin = 4;
    bool m_buttonsCentered = false;
    double m_buttonSize = window_controls::kButton;
    bool m_contentUnderButtons = false;
    bool m_closeOnly = false;
    double m_leadingInset = 0;
    View* m_content = nullptr;
    View* m_zone;
    HeaderButton* m_close;
    HeaderButton* m_minimize;
    HeaderButton* m_maximize;
};

} // namespace cutefish::ui
