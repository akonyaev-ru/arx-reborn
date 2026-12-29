/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn (based on Arx Libertatis).
 *
 * Arx Reborn is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Arx Reborn is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Arx Reborn.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef ARX_INPUT_GAMEPADMATH_H
#define ARX_INPUT_GAMEPADMATH_H

#include <algorithm>
#include <cmath>

#include "math/Types.h"
#include "math/Vector.h"

namespace gamepad_math {

/*!
 * Applies a smooth radial deadzone with non-linear response curve to raw [-1, 1] stick axes.
 * Zeroes drift strictly inside innerDeadzone and maps [inner, outer] smoothly onto [0, 1].
 */
[[nodiscard]] inline Vec2f applyRadialDeadzone(const Vec2f & raw,
                                               float innerDeadzone = 0.16f,
                                               float outerDeadzone = 0.94f,
                                               float responseExp = 1.65f) noexcept {
	const float mag = std::sqrt(raw.x * raw.x + raw.y * raw.y);
	if(mag <= innerDeadzone || mag <= 1e-6f) {
		return Vec2f(0.f);
	}
	const float span = std::max(outerDeadzone - innerDeadzone, 1e-4f);
	const float norm = glm::clamp((mag - innerDeadzone) / span, 0.f, 1.f);
	const float curved = std::pow(norm, std::max(responseExp, 1.f));
	return (raw / mag) * curved;
}

/*!
 * Frame-rate-independent camera delta (pixels/frame equivalent) from deadzone-filtered right stick.
 */
[[nodiscard]] inline Vec2f computeGamepadCameraDelta(const Vec2f & stick, float dtSec,
                                                     float yawSpeedPxPerSec = 920.f,
                                                     float pitchSpeedPxPerSec = 680.f) noexcept {
	const float dt = glm::clamp(dtSec, 0.f, 0.05f);
	return Vec2f(stick.x * yawSpeedPxPerSec * dt,
	             stick.y * pitchSpeedPxPerSec * dt);
}

} // namespace gamepad_math

#endif // ARX_INPUT_GAMEPADMATH_H
