// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <memory>
#include <string>

#include "ui/toggle_control.h"

namespace cutefish::ui {

class Animation;

// A macOS 27-style Liquid Glass switch: an elongated pill track in the
// system accent colour when on, with a capsule thumb that lifts into a
// translucent glass lens when pressed.
class Switch : public ToggleControl
{
public:
    explicit Switch(std::string text = {});
    ~Switch() override;

protected:
    void checkedChanged(bool animated) override;
    void paintIndicator(Painter& painter, const RectF& rect) override;

private:
    // 0 off, 1 on; animated between.
    double m_handle = 0;
    double m_color = 0;
    double m_handleFrom = 0;
    double m_colorFrom = 0;
    std::unique_ptr<Animation> m_handleAnimation;
    std::unique_ptr<Animation> m_colorAnimation;
};

} // namespace cutefish::ui
