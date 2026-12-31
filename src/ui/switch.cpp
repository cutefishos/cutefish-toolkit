// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "ui/color_provider.h"
#include "ui/switch.h"

#include <algorithm>
#include <chrono>
#include <unordered_map>

#include "ui/animation.h"
#include "ui/painter.h"
#include "ui/theme.h"

namespace cutefish::ui {

// Scaled to Cutefish's 20px control height matching macOS 27's 64x28 / 38x24
// elongated pill proportions (track 2.20:1, capsule thumb 1.56:1, 34% travel).
static constexpr SizeF kIndicator = {44, 20};
static constexpr double kHandleWidth = 25;
static constexpr double kHandleHeight = 16;
static constexpr double kHandlePressedWidth = 29;
static constexpr double kHandlePressedHeight = 18;
static constexpr double kHandleMargin = 2;

namespace {

struct PressState
{
    double value = 0;
    double from = 0;
    double target = 0;
    std::unique_ptr<Animation> animation;
};

std::unordered_map<const Switch*, PressState>& pressStates()
{
    static std::unordered_map<const Switch*, PressState> states;
    return states;
}

} // namespace

static Color mix(Color from, Color to, double t)
{
    const auto channel = [t](uint8_t a, uint8_t b) { return uint8_t(a + (b - a) * t + 0.5); };
    return {channel(from.r, to.r), channel(from.g, to.g), channel(from.b, to.b), channel(from.a, to.a)};
}

Switch::Switch(std::string text)
    : ToggleControl(std::move(text), kIndicator, 8, Kind::Switch)
{
}

Switch::~Switch()
{
    pressStates().erase(this);
}

void Switch::checkedChanged(bool animated)
{
    const double target = isChecked() ? 1 : 0;
    if (!animated || !window()) {
        // A state set from code, such as a page loading its values, snaps.
        m_handle = m_color = target;
        return;
    }
    if (!m_handleAnimation) {
        m_handleAnimation = std::make_unique<Animation>(window());
        m_handleAnimation->setDuration(std::chrono::milliseconds(240));
        m_handleAnimation->setEasing(Animation::Easing::OutCubic);
        m_handleAnimation->onUpdate = [this](double value) {
            m_handle = m_handleFrom + ((isChecked() ? 1 : 0) - m_handleFrom) * value;
            requestPaint();
        };
        m_colorAnimation = std::make_unique<Animation>(window());
        m_colorAnimation->setDuration(std::chrono::milliseconds(160));
        m_colorAnimation->setEasing(Animation::Easing::InOutCubic);
        m_colorAnimation->onUpdate = [this](double value) {
            m_color = m_colorFrom + ((isChecked() ? 1 : 0) - m_colorFrom) * value;
            requestPaint();
        };
    }
    m_handleFrom = m_handle;
    m_colorFrom = m_color;
    m_handleAnimation->start();
    m_colorAnimation->start();
}

void Switch::paintIndicator(Painter& painter, const RectF& rect)
{
    // Track press-lens animation out-of-line to keep Switch's ABI unchanged.
    const bool pressed = isPressed() && isEnabled();
    const double pressTarget = pressed ? 1.0 : 0.0;
    double press = pressTarget;
    auto& states = pressStates();
    if (pressed || states.contains(this)) {
        PressState& state = states[this];
        if (state.target != pressTarget) {
            state.target = pressTarget;
            if (!window()) {
                state.value = pressTarget;
            } else {
                if (!state.animation) {
                    state.animation = std::make_unique<Animation>(window());
                    state.animation->setEasing(Animation::Easing::OutCubic);
                    state.animation->onUpdate = [this](double t) {
                        auto it = pressStates().find(this);
                        if (it == pressStates().end())
                            return;
                        it->second.value = it->second.from + (it->second.target - it->second.from) * t;
                        requestPaint();
                    };
                }
                state.from = state.value;
                state.animation->setDuration(std::chrono::milliseconds(pressed ? 110 : 170));
                state.animation->start();
            }
        }
        press = state.value;
        if (!pressed && press <= 0.001 && (!state.animation || !state.animation->isRunning()))
            states.erase(this);
    }

    painter.save();
    if (!isEnabled())
        painter.multiplyOpacity(0.5);

    const bool dark = Theme::current().darkMode;
    const double trackRadius = rect.height / 2;
    const Color trackBase = mix(color(ColorId::SwitchTrack), color(ColorId::SwitchTrackOn), m_color);
    const Color trackRim = dark ? Color {255, 255, 255, 28} : Color {0, 0, 0, 20};
    painter.drawSmoothRectangle(rect, trackRadius, trackBase, 0.5, trackRim);

    // Subtle vertical glass depth inside the track (slightly shaded top, soft
    // bottom sheen so the accent fill reads smoothly).
    const Color shadeTop = mix(Color {0, 0, 0, uint8_t(dark ? 28 : 22)}, Color {0, 0, 0, 14}, m_color);
    const Color sheenBottom = mix(Color {255, 255, 255, uint8_t(dark ? 18 : 28)},
                                  Color {255, 255, 255, 36}, m_color);
    painter.fillRoundedRect(rect, trackRadius, LinearGradient::vertical(rect, shadeTop, sheenBottom));

    // Elongated macOS 27 capsule thumb that stretches inward and becomes a
    // translucent Liquid Glass droplet when pressed.
    const double extraW = (kHandlePressedWidth - kHandleWidth) * press;
    const double handleW = kHandleWidth + extraW;
    const double handleH = kHandleHeight + (kHandlePressedHeight - kHandleHeight) * press;
    const double travel = rect.width - kHandleWidth - 2 * kHandleMargin;
    const RectF handle = {rect.x + kHandleMargin + travel * m_handle - extraW * m_handle,
                          rect.y + (rect.height - handleH) / 2, handleW, handleH};
    const double handleRadius = handleH / 2;

    // Soft floating contact shadow under the capsule.
    const Color shadow = Color {0, 0, 0, uint8_t(48 + 20 * press)};
    painter.drawShadow(handle, handleRadius, 1.3 + 0.6 * press, shadow, {0, 0.8 + 0.5 * press});

    // Rest: glossy white capsule; pressed: translucent glass letting the track
    // glow through with a bright specular rim.
    const Color baseHandle = color(ColorId::SwitchHandle);
    const double fillAlpha = 1.0 - 0.46 * press;
    const Color topFill = mix(baseHandle, Color::rgb(0xFFFFFF), 0.12).withAlpha(fillAlpha);
    const Color bottomFill = mix(baseHandle, Color::rgb(0xE8E8EC), 0.55 - 0.25 * press)
                                     .withAlpha(std::max(0.0, fillAlpha - 0.08 * press));
    const Color restRim = dark ? Color {255, 255, 255, 165} : Color {0, 0, 0, 22};
    const Color pressRim = Color {255, 255, 255, 238};
    const Color handleRim = mix(restRim, pressRim, press);
    const double rimWidth = 0.5 + 0.5 * press;

    painter.fillRoundedRect(handle, handleRadius, LinearGradient::vertical(handle, topFill, bottomFill));
    painter.drawSmoothRectangle(handle, handleRadius, Color {0, 0, 0, 0}, rimWidth, handleRim);
    painter.restore();
}

} // namespace cutefish::ui
