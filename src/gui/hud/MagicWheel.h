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

#ifndef ARX_GUI_HUD_MAGICWHEEL_H
#define ARX_GUI_HUD_MAGICWHEEL_H

#include <cstddef>

#include "math/Vector.h"

class Font;

/*!
 * Optional Xbox/Steam-Deck-inspired Circular Arcane Radial Magic Wheel for casting or precasting
 * any spell whose runes the player already owns (works with Gamepad LB and Keyboard Z).
 * Original rune-drawing via Magic Mode remains 100% intact.
 */
class MagicWheelGui {
	
public:
	
	~MagicWheelGui();
	
	void reset();
	void releaseFonts();
	void updateAndDraw();
	bool isOpen() const noexcept { return m_open; }
	
private:
	
	void ensureFonts(float uiScale);
	
	bool m_open = false;
	size_t m_page = 0;
	int m_selectedIndex = -1;
	Vec2f m_mouseAimOffset = Vec2f(0.f);
	
	Font * m_titleFont = nullptr;
	Font * m_subFont = nullptr;
	unsigned m_cachedTitleSize = 0;
	unsigned m_cachedSubSize = 0;
	
};

extern MagicWheelGui g_magicWheelGui;
extern bool g_forceMagicWheel;

#endif // ARX_GUI_HUD_MAGICWHEEL_H
