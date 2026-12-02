// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include "ui/painter.h"

namespace cutefish::ui {

// Painter::drawOuterShadow blurring the path on every draw instead of drawing
// a kept mask.
void drawBlurredOuterShadow(Painter& painter, const RectF& rect, double radius, Corners corners, double sigma,
                            Color color, PointF offset = {});

} // namespace cutefish::ui
