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
#include <cstddef>

#include <glm/gtc/constants.hpp>

#include "math/Types.h"
#include "math/Vector.h"

namespace gamepad_math {

struct RadialPageSlice {
	size_t pageStart = 0;
	size_t pageCount = 0;
	size_t totalPages = 1;
	size_t clampedPage = 0;
};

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
 * Maps a 2D direction vector (stick or mouse offset from wheel center, +X right, +Y down)
 * to a clockwise radial slice index [0 .. itemCount - 1] starting from top (12 o'clock = 0).
 * Returns -1 when magnitude is inside minRadius (center cancel zone) or itemCount == 0.
 */
[[nodiscard]] inline int computeRadialWheelSlice(const Vec2f & offset, size_t itemCount,
                                                 float minRadius = 0.25f) noexcept {
	if(itemCount == 0) {
		return -1;
	}
	const float mag = std::sqrt(offset.x * offset.x + offset.y * offset.y);
	if(mag < minRadius) {
		return -1;
	}
	// Clockwise angle starting from 12 o'clock (0, -1): atan2(x, -y) in [-pi, pi]
	float angle = std::atan2(offset.x, -offset.y);
	if(angle < 0.f) {
		angle += glm::two_pi<float>();
	}
	const float sector = glm::two_pi<float>() / float(itemCount);
	const float shifted = std::fmod(angle + sector * 0.5f, glm::two_pi<float>());
	const int idx = int(std::floor(shifted / sector));
	return glm::clamp(idx, 0, int(itemCount) - 1);
}

/*!
 * Computes 2D center position of radial wheel slot `index` clockwise from 12 o'clock (-Y).
 */
[[nodiscard]] inline Vec2f computeRadialSlotPosition(const Vec2f & center, float radius,
                                                     size_t index, size_t count) noexcept {
	if(count == 0) {
		return center;
	}
	const float angle = (glm::two_pi<float>() * float(index)) / float(count);
	return Vec2f(center.x + std::sin(angle) * radius,
	             center.y - std::cos(angle) * radius);
}

/*!
 * Computes safe paginated slice bounds for a radial wheel displaying up to `maxPerPage` items.
 */
[[nodiscard]] inline RadialPageSlice selectMagicWheelPageSlice(size_t totalItems, size_t page,
                                                               size_t maxPerPage = 8) noexcept {
	RadialPageSlice out;
	if(maxPerPage == 0) {
		maxPerPage = 1;
	}
	if(totalItems == 0) {
		return out;
	}
	out.totalPages = (totalItems + maxPerPage - 1) / maxPerPage;
	out.clampedPage = page % out.totalPages;
	out.pageStart = out.clampedPage * maxPerPage;
	out.pageCount = std::min(maxPerPage, totalItems - out.pageStart);
	return out;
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
