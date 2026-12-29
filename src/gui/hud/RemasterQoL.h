/*
 * Copyright 2026 Arx Reborn Team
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

#ifndef ARX_GUI_HUD_REMASTERQOL_H
#define ARX_GUI_HUD_REMASTERQOL_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>

#include "graphics/Color.h"

namespace remaster_qol {

struct StealthExposureState {
	float exposure = 0.f;      // 0.0 = deep shadow / invisible, 0.5 = detection threshold, 1.0 = fully lit / torch
	bool visible = false;      // Whether the Light Gem HUD indicator should be displayed
	bool hidden = false;       // Matches actual NPC detection rule: invisible || (!torch && playerColor < threshold)
	bool torchExposed = false; // Lit torch overrides shadow stealth in NPC.cpp
	bool invisible = false;    // Player invisibility spell active
};

inline StealthExposureState computeStealthExposure(float playerColor, float stealthThreshold,
                                                   bool isSneaking, bool hasLitTorch,
                                                   float invisibility) noexcept {
	StealthExposureState state;
	state.invisible = (invisibility > 0.f);
	
	if(state.invisible) {
		state.exposure = 0.f;
		state.hidden = true;
		state.visible = true;
		return state;
	}
	
	if(hasLitTorch) {
		state.exposure = 1.f;
		state.hidden = false;
		state.torchExposed = true;
		state.visible = isSneaking || (playerColor < stealthThreshold);
		return state;
	}
	
	const float threshold = std::max(stealthThreshold, 1.f);
	const bool inShadow = (playerColor < threshold);
	state.hidden = inShadow;
	state.visible = isSneaking || inShadow;
	
	if(inShadow) {
		const float shadowSpan = std::min(threshold, 22.f);
		const float shadowFloor = std::max(0.f, threshold - shadowSpan);
		const float denom = std::max(threshold - shadowFloor, 1.f);
		const float t = std::clamp((playerColor - shadowFloor) / denom, 0.f, 1.f);
		state.exposure = t * 0.48f;
	} else {
		const float litSpan = 32.f;
		const float t = std::clamp((playerColor - threshold) / litSpan, 0.f, 1.f);
		state.exposure = 0.52f + t * 0.48f;
	}
	
	return state;
}

inline Color stealthExposureColor(const StealthExposureState & state, float pulse = 0.f) noexcept {
	auto lerpChannel = [](float a, float b, float t) noexcept {
		return std::clamp(a + (b - a) * std::clamp(t, 0.f, 1.f), 0.f, 1.f);
	};
	
	if(state.invisible) {
		const float glow = 0.85f + 0.15f * std::clamp(pulse, 0.f, 1.f);
		return Color::rgb(0.45f * glow, 0.82f * glow, 1.0f);
	}
	
	if(state.torchExposed) {
		const float glow = 0.88f + 0.12f * std::clamp(pulse, 0.f, 1.f);
		return Color::rgb(1.0f, 0.54f * glow, 0.18f * glow);
	}
	
	const float e = std::clamp(state.exposure, 0.f, 1.f);
	if(e < 0.5f) {
		// Deep shadow moon-sapphire -> cautious teal-amber near threshold
		const float t = std::clamp(e / 0.48f, 0.f, 1.f);
		return Color::rgb(lerpChannel(0.28f, 0.90f, t * t),
		                  lerpChannel(0.68f, 0.80f, t),
		                  lerpChannel(0.92f, 0.34f, t));
	}
	
	// Exposed warm amber -> bright sunlit gold
	const float t = std::clamp((e - 0.52f) / 0.48f, 0.f, 1.f);
	const float boost = 0.92f + 0.08f * std::clamp(pulse, 0.f, 1.f);
	return Color::rgb(lerpChannel(0.95f, 1.00f, t),
	                  lerpChannel(0.66f, 0.86f, t) * boost,
	                  lerpChannel(0.24f, 0.42f, t) * boost);
}

inline std::string toAsciiLower(std::string_view input) {
	std::string out;
	out.reserve(input.size());
	for(char ch : input) {
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return out;
}

//! Identifies loose key items (e.g. key_base, key_bank, mauld_key, dissident_key) while excluding keyrings and non-keys.
inline bool isKeyItemClassName(std::string_view className) {
	if(className.empty()) {
		return false;
	}
	const std::string lower = toAsciiLower(className);
	if(lower.rfind("keyring", 0) == 0) {
		return false;
	}
	if(lower == "key") {
		return true;
	}
	if(lower.rfind("key_", 0) == 0) {
		return true;
	}
	if(lower.size() >= 4 && lower.compare(lower.size() - 4, 4, "_key") == 0) {
		return true;
	}
	return lower.find("_key_") != std::string::npos;
}

//! Matches an entity's local ASL `£key` variable against a candidate key idString (supports == and ISIN lists).
inline bool matchesDoorKeySpec(std::string_view keySpec, std::string_view keyId) {
	if(keySpec.empty() || keyId.empty()) {
		return false;
	}
	const std::string specLower = toAsciiLower(keySpec);
	if(specLower == "nokey" || specLower == "none") {
		return false;
	}
	const std::string idLower = toAsciiLower(keyId);
	if(specLower == idLower) {
		return true;
	}
	// Mirrors ASL `^$PARAM1 ISIN £key` used by light_door.asl and chest_metal.asl
	const size_t pos = specLower.find(idLower);
	if(pos == std::string::npos) {
		return false;
	}
	// Guard against prefix accidents such as matching "key_base_0001" inside "key_base_00010"
	const bool leftOk = (pos == 0) || !std::isalnum(static_cast<unsigned char>(specLower[pos - 1]));
	const size_t endPos = pos + idLower.size();
	const bool rightOk = (endPos == specLower.size()) || !std::isdigit(static_cast<unsigned char>(specLower[endPos]));
	return leftOk && rightOk;
}

//! Formats a compact 1-2 character HUD keycap label for precast quick-slots (fallback to 1..3).
inline std::string formatPrecastHotkeyBadge(std::string_view rawKeyName, size_t slotIndex) {
	std::string fallback = std::to_string(slotIndex + 1);
	if(rawKeyName.empty() || rawKeyName == "---") {
		return fallback;
	}
	std::string upper;
	upper.reserve(rawKeyName.size());
	for(char ch : rawKeyName) {
		upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
	}
	if(upper.rfind("NUMPAD", 0) == 0 && upper.size() > 6) {
		upper.erase(0, 6);
	} else if(upper.rfind("KP_", 0) == 0 && upper.size() > 3) {
		upper.erase(0, 3);
	} else if(upper.rfind("KP", 0) == 0 && upper.size() == 3) {
		upper.erase(0, 2);
	}
	// Trim spaces
	upper.erase(std::remove_if(upper.begin(), upper.end(), [](unsigned char c) {
		return std::isspace(c) != 0;
	}), upper.end());
	if(upper.empty() || upper.size() > 2) {
		return fallback;
	}
	return upper;
}

} // namespace remaster_qol

#endif // ARX_GUI_HUD_REMASTERQOL_H
