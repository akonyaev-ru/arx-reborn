/*
 * Copyright 2011-2022 Arx Libertatis Team (see the AUTHORS file)
 * Copyright 2026 Arx Reborn Contributors (modified for native SDL3 support)
 *
 * This file is part of Arx Libertatis / Arx Reborn.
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

#ifndef ARX_INPUT_SDL3INPUTBACKEND_H
#define ARX_INPUT_SDL3INPUTBACKEND_H

#include <stddef.h>
#include <string>

#include <SDL3/SDL.h>

#include "input/InputBackend.h"
#include "input/Keyboard.h"
#include "input/Mouse.h"
#include "input/TextInput.h"
#include "math/Types.h"
#include "math/Vector.h"
#include "platform/Platform.h"
#include "window/SDL3Window.h"

class SDL3InputBackend final : public InputBackend {
	
public:
	
	explicit SDL3InputBackend(SDL3Window * window);
	~SDL3InputBackend() override;
	
	bool update() override;
	
	// Mouse
	bool setMouseMode(Mouse::Mode mode) override;
	bool getAbsoluteMouseCoords(int & absX, int & absY) const override;
	void setAbsoluteMouseCoords(int absX, int absY) override;
	void getRelativeMouseCoords(int & relX, int & relY, int & wheelDir) const override;
	void getRelativeMouseCoordsFloat(float & relX, float & relY, int & wheelDir) const override;
	void getMouseButtonClickCount(int buttonId, int & numClick, int & numUnClick) const override;
	
	// Keyboard
	bool isKeyboardKeyPressed(int keyId) const override;
	void startTextInput(const Rect & box, TextInputHandler * handler) override;
	void stopTextInput() override;
	std::string getKeyName(Keyboard::Key key) const override;
	
	// Gamepad (native SDL3 Xbox / DualSense / Steam Deck)
	bool isGamepadConnected() const override { return m_gamepad != nullptr; }
	bool isGamepadActive() const override { return m_gamepad != nullptr && m_gamepadActive; }
	bool isGamepadWheelHeld() const override { return m_gamepad != nullptr && m_gamepadWheelHeld; }
	Vec2f getGamepadWheelAxis() const override { return m_gamepadWheelAxis; }
	bool consumeGamepadWheelPrecastPress() override;
	int consumeGamepadWheelPageDelta() override;
	void rumbleGamepad(float lowFreq, float highFreq, u32 durationMs) override;
	
	void onEvent(const SDL_Event & event);
	
private:
	
	void openFirstAvailableGamepad();
	void closeGamepad();
	void updateGamepad(float dtSec);
	void setGamepadVirtualButton(Mouse::Button btn, bool down, bool & prevState);
	
	SDL3Window * m_window;
	
	TextInputHandler * m_textHandler;
	std::string m_editText;
	size_t m_editCursorPos;
	size_t m_editCursorLength;
	
	float wheelAccum;
	Vec2i cursorAbs;
	Vec2i cursorRel;
	Vec2f cursorRelFloat;
	Vec2f cursorRelAccum;
	bool cursorInWindow;
	bool m_mouseRelativeMode;
	bool keyStates[Keyboard::KeyCount];
	bool gamepadKeyStates[Keyboard::KeyCount];
	size_t clickCount[Mouse::ButtonCount];
	size_t unclickCount[Mouse::ButtonCount];
	
	int currentWheel;
	size_t currentClickCount[Mouse::ButtonCount];
	size_t currentUnclickCount[Mouse::ButtonCount];
	
	// Native SDL3 Gamepad state
	SDL_Gamepad * m_gamepad;
	SDL_JoystickID m_gamepadId;
	Uint64 m_lastUpdateNs;
	bool m_gamepadActive;
	bool m_gamepadWheelHeld;
	Vec2f m_gamepadWheelAxis;
	bool m_gamepadWheelPrecastPressed;
	int m_gamepadWheelPageDelta;
	bool m_gpRtDown;
	bool m_gpLtDown;
	bool m_gpSouthClickDown;
	bool m_gpR3ClickDown;
	Vec2f m_gpCursorFrac;
	
};

#endif // ARX_INPUT_SDL3INPUTBACKEND_H
