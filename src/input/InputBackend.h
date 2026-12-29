/*
 * Copyright 2011-2022 Arx Libertatis Team (see the AUTHORS file)
 *
 * This file is part of Arx Libertatis.
 *
 * Arx Libertatis is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Arx Libertatis is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Arx Libertatis.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef ARX_INPUT_INPUTBACKEND_H
#define ARX_INPUT_INPUTBACKEND_H

#include <string>

#include "input/Keyboard.h"
#include "input/Mouse.h"
#include "math/Types.h"


class TextInputHandler;
class Window;

class InputBackend {
	
public:
	
	virtual bool update() = 0;
	
	// Mouse
	virtual bool setMouseMode(Mouse::Mode mode) = 0;
	//! return true if the mouse position is currently being updated
	virtual bool getAbsoluteMouseCoords(int & absX, int & absY) const = 0;
	virtual void setAbsoluteMouseCoords(int absX, int absY) = 0;
	virtual void getRelativeMouseCoords(int & relX, int & relY, int & wheelDir) const = 0;
	virtual void getRelativeMouseCoordsFloat(float & relX, float & relY, int & wheelDir) const {
		int rx = 0, ry = 0;
		getRelativeMouseCoords(rx, ry, wheelDir);
		relX = float(rx);
		relY = float(ry);
	}
	virtual void getMouseButtonClickCount(int buttonId, int & _iNumClick, int & _iNumUnClick) const = 0;
	
	// Keyboard
	virtual bool isKeyboardKeyPressed(int keyId) const = 0;
	virtual void startTextInput(const Rect & box, TextInputHandler * handler) = 0;
	virtual void stopTextInput() = 0;
	virtual std::string getKeyName(Keyboard::Key key) const = 0;
	
	// Gamepad (optional; implemented by SDL3InputBackend)
	virtual bool isGamepadConnected() const { return false; }
	virtual bool isGamepadActive() const { return false; }
	virtual bool isGamepadWheelHeld() const { return false; }
	virtual Vec2f getGamepadWheelAxis() const { return Vec2f(0.f); }
	virtual bool consumeGamepadWheelPrecastPress() { return false; }
	virtual int consumeGamepadWheelPageDelta() { return 0; }
	virtual void rumbleGamepad(float lowFreq, float highFreq, u32 durationMs) {
		ARX_UNUSED(lowFreq);
		ARX_UNUSED(highFreq);
		ARX_UNUSED(durationMs);
	}
	
protected:
	
	virtual ~InputBackend() = default;
	
};

#endif // ARX_INPUT_INPUTBACKEND_H
