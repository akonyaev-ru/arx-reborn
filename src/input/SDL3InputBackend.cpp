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

#include "input/SDL3InputBackend.h"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "input/GamepadMath.h"
#include "io/log/Logger.h"
#include "math/Rectangle.h"
#include "platform/PlatformConfig.h"

static Keyboard::Key sdl3ToArxKey[SDL_SCANCODE_COUNT];

static Mouse::Button sdl3ToArxButton[10];

SDL3InputBackend::SDL3InputBackend(SDL3Window * window)
	: m_window(window)
	, m_textHandler(nullptr)
	, m_editCursorPos(0)
	, m_editCursorLength(0)
	, wheelAccum(0.f)
	, cursorAbs(0)
	, cursorRel(0)
	, cursorRelFloat(0.f)
	, cursorRelAccum(0.f)
	, cursorInWindow(false)
	, m_mouseRelativeMode(false)
	, currentWheel(0)
	, m_gamepad(nullptr)
	, m_gamepadId(0)
	, m_lastUpdateNs(SDL_GetTicksNS())
	, m_gamepadActive(false)
	, m_gamepadWheelHeld(false)
	, m_gamepadWheelAxis(0.f)
	, m_gamepadWheelPrecastPressed(false)
	, m_gamepadWheelPageDelta(0)
	, m_gpRtDown(false)
	, m_gpLtDown(false)
	, m_gpSouthClickDown(false)
	, m_gpR3ClickDown(false)
	, m_gpCursorFrac(0.f)
{
	
	arx_assert(window != nullptr);
	
	std::fill_n(sdl3ToArxKey, std::size(sdl3ToArxKey), Keyboard::Key_Invalid);
	
	sdl3ToArxKey[SDL_SCANCODE_BACKSPACE] = Keyboard::Key_Backspace;
	sdl3ToArxKey[SDL_SCANCODE_TAB] = Keyboard::Key_Tab;
	sdl3ToArxKey[SDL_SCANCODE_RETURN] = Keyboard::Key_Enter;
	sdl3ToArxKey[SDL_SCANCODE_PAUSE] = Keyboard::Key_Pause;
	sdl3ToArxKey[SDL_SCANCODE_ESCAPE] = Keyboard::Key_Escape;
	sdl3ToArxKey[SDL_SCANCODE_SPACE] = Keyboard::Key_Spacebar;
	sdl3ToArxKey[SDL_SCANCODE_COMMA] = Keyboard::Key_Comma;
	sdl3ToArxKey[SDL_SCANCODE_MINUS] = Keyboard::Key_Minus;
	sdl3ToArxKey[SDL_SCANCODE_PERIOD] = Keyboard::Key_Period;
	sdl3ToArxKey[SDL_SCANCODE_SLASH] = Keyboard::Key_Slash;
	sdl3ToArxKey[SDL_SCANCODE_APOSTROPHE] = Keyboard::Key_Apostrophe;
	sdl3ToArxKey[SDL_SCANCODE_GRAVE] = Keyboard::Key_Grave;
	sdl3ToArxKey[SDL_SCANCODE_0] = Keyboard::Key_0;
	sdl3ToArxKey[SDL_SCANCODE_1] = Keyboard::Key_1;
	sdl3ToArxKey[SDL_SCANCODE_2] = Keyboard::Key_2;
	sdl3ToArxKey[SDL_SCANCODE_3] = Keyboard::Key_3;
	sdl3ToArxKey[SDL_SCANCODE_4] = Keyboard::Key_4;
	sdl3ToArxKey[SDL_SCANCODE_5] = Keyboard::Key_5;
	sdl3ToArxKey[SDL_SCANCODE_6] = Keyboard::Key_6;
	sdl3ToArxKey[SDL_SCANCODE_7] = Keyboard::Key_7;
	sdl3ToArxKey[SDL_SCANCODE_8] = Keyboard::Key_8;
	sdl3ToArxKey[SDL_SCANCODE_9] = Keyboard::Key_9;
	sdl3ToArxKey[SDL_SCANCODE_SEMICOLON] = Keyboard::Key_Semicolon;
	sdl3ToArxKey[SDL_SCANCODE_EQUALS] = Keyboard::Key_Equals;
	sdl3ToArxKey[SDL_SCANCODE_LEFTBRACKET] = Keyboard::Key_LeftBracket;
	sdl3ToArxKey[SDL_SCANCODE_BACKSLASH] = Keyboard::Key_Backslash;
	sdl3ToArxKey[SDL_SCANCODE_NONUSHASH] = Keyboard::Key_Backslash;
	sdl3ToArxKey[SDL_SCANCODE_NONUSBACKSLASH] = Keyboard::Key_Backslash;
	sdl3ToArxKey[SDL_SCANCODE_RIGHTBRACKET] = Keyboard::Key_RightBracket;
	sdl3ToArxKey[SDL_SCANCODE_A] = Keyboard::Key_A;
	sdl3ToArxKey[SDL_SCANCODE_B] = Keyboard::Key_B;
	sdl3ToArxKey[SDL_SCANCODE_C] = Keyboard::Key_C;
	sdl3ToArxKey[SDL_SCANCODE_D] = Keyboard::Key_D;
	sdl3ToArxKey[SDL_SCANCODE_E] = Keyboard::Key_E;
	sdl3ToArxKey[SDL_SCANCODE_F] = Keyboard::Key_F;
	sdl3ToArxKey[SDL_SCANCODE_G] = Keyboard::Key_G;
	sdl3ToArxKey[SDL_SCANCODE_H] = Keyboard::Key_H;
	sdl3ToArxKey[SDL_SCANCODE_I] = Keyboard::Key_I;
	sdl3ToArxKey[SDL_SCANCODE_J] = Keyboard::Key_J;
	sdl3ToArxKey[SDL_SCANCODE_K] = Keyboard::Key_K;
	sdl3ToArxKey[SDL_SCANCODE_L] = Keyboard::Key_L;
	sdl3ToArxKey[SDL_SCANCODE_M] = Keyboard::Key_M;
	sdl3ToArxKey[SDL_SCANCODE_N] = Keyboard::Key_N;
	sdl3ToArxKey[SDL_SCANCODE_O] = Keyboard::Key_O;
	sdl3ToArxKey[SDL_SCANCODE_P] = Keyboard::Key_P;
	sdl3ToArxKey[SDL_SCANCODE_Q] = Keyboard::Key_Q;
	sdl3ToArxKey[SDL_SCANCODE_R] = Keyboard::Key_R;
	sdl3ToArxKey[SDL_SCANCODE_S] = Keyboard::Key_S;
	sdl3ToArxKey[SDL_SCANCODE_T] = Keyboard::Key_T;
	sdl3ToArxKey[SDL_SCANCODE_U] = Keyboard::Key_U;
	sdl3ToArxKey[SDL_SCANCODE_V] = Keyboard::Key_V;
	sdl3ToArxKey[SDL_SCANCODE_W] = Keyboard::Key_W;
	sdl3ToArxKey[SDL_SCANCODE_X] = Keyboard::Key_X;
	sdl3ToArxKey[SDL_SCANCODE_Y] = Keyboard::Key_Y;
	sdl3ToArxKey[SDL_SCANCODE_Z] = Keyboard::Key_Z;
	sdl3ToArxKey[SDL_SCANCODE_DELETE] = Keyboard::Key_Delete;
	sdl3ToArxKey[SDL_SCANCODE_KP_0] = Keyboard::Key_NumPad0;
	sdl3ToArxKey[SDL_SCANCODE_KP_1] = Keyboard::Key_NumPad1;
	sdl3ToArxKey[SDL_SCANCODE_KP_2] = Keyboard::Key_NumPad2;
	sdl3ToArxKey[SDL_SCANCODE_KP_3] = Keyboard::Key_NumPad3;
	sdl3ToArxKey[SDL_SCANCODE_KP_4] = Keyboard::Key_NumPad4;
	sdl3ToArxKey[SDL_SCANCODE_KP_5] = Keyboard::Key_NumPad5;
	sdl3ToArxKey[SDL_SCANCODE_KP_6] = Keyboard::Key_NumPad6;
	sdl3ToArxKey[SDL_SCANCODE_KP_7] = Keyboard::Key_NumPad7;
	sdl3ToArxKey[SDL_SCANCODE_KP_8] = Keyboard::Key_NumPad8;
	sdl3ToArxKey[SDL_SCANCODE_KP_9] = Keyboard::Key_NumPad9;
	sdl3ToArxKey[SDL_SCANCODE_KP_PERIOD] = Keyboard::Key_NumPoint;
	sdl3ToArxKey[SDL_SCANCODE_KP_DIVIDE] = Keyboard::Key_NumDivide;
	sdl3ToArxKey[SDL_SCANCODE_KP_MULTIPLY] = Keyboard::Key_NumMultiply;
	sdl3ToArxKey[SDL_SCANCODE_KP_MINUS] = Keyboard::Key_NumSubtract;
	sdl3ToArxKey[SDL_SCANCODE_KP_PLUS] = Keyboard::Key_NumAdd;
	sdl3ToArxKey[SDL_SCANCODE_KP_ENTER] = Keyboard::Key_NumPadEnter;
	sdl3ToArxKey[SDL_SCANCODE_KP_EQUALS] = Keyboard::Key_NumPadEnter;
	sdl3ToArxKey[SDL_SCANCODE_KP_COMMA] = Keyboard::Key_NumComma;
	sdl3ToArxKey[SDL_SCANCODE_KP_00] = Keyboard::Key_Num00;
	sdl3ToArxKey[SDL_SCANCODE_KP_000] = Keyboard::Key_Num000;
	sdl3ToArxKey[SDL_SCANCODE_KP_LEFTPAREN] = Keyboard::Key_NumLeftParen;
	sdl3ToArxKey[SDL_SCANCODE_KP_RIGHTPAREN] = Keyboard::Key_NumRightParen;
	sdl3ToArxKey[SDL_SCANCODE_KP_LEFTBRACE] = Keyboard::Key_NumLeftBrace;
	sdl3ToArxKey[SDL_SCANCODE_KP_RIGHTBRACE] = Keyboard::Key_NumRightBrace;
	sdl3ToArxKey[SDL_SCANCODE_KP_TAB] = Keyboard::Key_NumTab;
	sdl3ToArxKey[SDL_SCANCODE_KP_BACKSPACE] = Keyboard::Key_NumBackspace;
	sdl3ToArxKey[SDL_SCANCODE_KP_A] = Keyboard::Key_NumA;
	sdl3ToArxKey[SDL_SCANCODE_KP_B] = Keyboard::Key_NumB;
	sdl3ToArxKey[SDL_SCANCODE_KP_C] = Keyboard::Key_NumC;
	sdl3ToArxKey[SDL_SCANCODE_KP_D] = Keyboard::Key_NumD;
	sdl3ToArxKey[SDL_SCANCODE_KP_E] = Keyboard::Key_NumE;
	sdl3ToArxKey[SDL_SCANCODE_KP_F] = Keyboard::Key_NumF;
	sdl3ToArxKey[SDL_SCANCODE_KP_XOR] = Keyboard::Key_NumXor;
	sdl3ToArxKey[SDL_SCANCODE_KP_POWER] = Keyboard::Key_NumPower;
	sdl3ToArxKey[SDL_SCANCODE_KP_PERCENT] = Keyboard::Key_NumPercent;
	sdl3ToArxKey[SDL_SCANCODE_KP_LESS] = Keyboard::Key_NumLess;
	sdl3ToArxKey[SDL_SCANCODE_KP_GREATER] = Keyboard::Key_NumGreater;
	sdl3ToArxKey[SDL_SCANCODE_KP_AMPERSAND] = Keyboard::Key_NumAmpersand;
	sdl3ToArxKey[SDL_SCANCODE_KP_DBLAMPERSAND] = Keyboard::Key_NumDblAmpersand;
	sdl3ToArxKey[SDL_SCANCODE_KP_VERTICALBAR] = Keyboard::Key_NumVerticalBar;
	sdl3ToArxKey[SDL_SCANCODE_KP_DBLVERTICALBAR] = Keyboard::Key_NumDblVerticalBar;
	sdl3ToArxKey[SDL_SCANCODE_KP_COLON] = Keyboard::Key_NumColon;
	sdl3ToArxKey[SDL_SCANCODE_KP_HASH] = Keyboard::Key_NumHash;
	sdl3ToArxKey[SDL_SCANCODE_KP_SPACE] = Keyboard::Key_NumSpace;
	sdl3ToArxKey[SDL_SCANCODE_KP_AT] = Keyboard::Key_NumAt;
	sdl3ToArxKey[SDL_SCANCODE_KP_EXCLAM] = Keyboard::Key_NumExclam;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMSTORE] = Keyboard::Key_NumMemStore;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMRECALL] = Keyboard::Key_NumMemRecall;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMCLEAR] = Keyboard::Key_NumMemClear;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMADD] = Keyboard::Key_NumMemAdd;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMSUBTRACT] = Keyboard::Key_NumMemSubtract;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMMULTIPLY] = Keyboard::Key_NumMemMultiply;
	sdl3ToArxKey[SDL_SCANCODE_KP_MEMDIVIDE] = Keyboard::Key_NumMemDivide;
	sdl3ToArxKey[SDL_SCANCODE_KP_PLUSMINUS] = Keyboard::Key_NumPlusMinus;
	sdl3ToArxKey[SDL_SCANCODE_KP_CLEAR] = Keyboard::Key_NumClear;
	sdl3ToArxKey[SDL_SCANCODE_KP_CLEARENTRY] = Keyboard::Key_NumClearEntry;
	sdl3ToArxKey[SDL_SCANCODE_KP_BINARY] = Keyboard::Key_NumBinary;
	sdl3ToArxKey[SDL_SCANCODE_KP_OCTAL] = Keyboard::Key_NumOctal;
	sdl3ToArxKey[SDL_SCANCODE_KP_DECIMAL] = Keyboard::Key_NumDecimal;
	sdl3ToArxKey[SDL_SCANCODE_KP_HEXADECIMAL] = Keyboard::Key_NumHexadecimal;
	sdl3ToArxKey[SDL_SCANCODE_UP] = Keyboard::Key_UpArrow;
	sdl3ToArxKey[SDL_SCANCODE_DOWN] = Keyboard::Key_DownArrow;
	sdl3ToArxKey[SDL_SCANCODE_RIGHT] = Keyboard::Key_RightArrow;
	sdl3ToArxKey[SDL_SCANCODE_LEFT] = Keyboard::Key_LeftArrow;
	sdl3ToArxKey[SDL_SCANCODE_INSERT] = Keyboard::Key_Insert;
	sdl3ToArxKey[SDL_SCANCODE_HOME] = Keyboard::Key_Home;
	sdl3ToArxKey[SDL_SCANCODE_AC_HOME] = Keyboard::Key_Home;
	sdl3ToArxKey[SDL_SCANCODE_END] = Keyboard::Key_End;
	sdl3ToArxKey[SDL_SCANCODE_PAGEUP] = Keyboard::Key_PageUp;
	sdl3ToArxKey[SDL_SCANCODE_PAGEDOWN] = Keyboard::Key_PageDown;
	sdl3ToArxKey[SDL_SCANCODE_F1] = Keyboard::Key_F1;
	sdl3ToArxKey[SDL_SCANCODE_F2] = Keyboard::Key_F2;
	sdl3ToArxKey[SDL_SCANCODE_F3] = Keyboard::Key_F3;
	sdl3ToArxKey[SDL_SCANCODE_F4] = Keyboard::Key_F4;
	sdl3ToArxKey[SDL_SCANCODE_F5] = Keyboard::Key_F5;
	sdl3ToArxKey[SDL_SCANCODE_F6] = Keyboard::Key_F6;
	sdl3ToArxKey[SDL_SCANCODE_F7] = Keyboard::Key_F7;
	sdl3ToArxKey[SDL_SCANCODE_F8] = Keyboard::Key_F8;
	sdl3ToArxKey[SDL_SCANCODE_F9] = Keyboard::Key_F9;
	sdl3ToArxKey[SDL_SCANCODE_F10] = Keyboard::Key_F10;
	sdl3ToArxKey[SDL_SCANCODE_F11] = Keyboard::Key_F11;
	sdl3ToArxKey[SDL_SCANCODE_F12] = Keyboard::Key_F12;
	sdl3ToArxKey[SDL_SCANCODE_F13] = Keyboard::Key_F13;
	sdl3ToArxKey[SDL_SCANCODE_F14] = Keyboard::Key_F14;
	sdl3ToArxKey[SDL_SCANCODE_F15] = Keyboard::Key_F15;
	sdl3ToArxKey[SDL_SCANCODE_F16] = Keyboard::Key_F16;
	sdl3ToArxKey[SDL_SCANCODE_F17] = Keyboard::Key_F17;
	sdl3ToArxKey[SDL_SCANCODE_F18] = Keyboard::Key_F18;
	sdl3ToArxKey[SDL_SCANCODE_F19] = Keyboard::Key_F19;
	sdl3ToArxKey[SDL_SCANCODE_F20] = Keyboard::Key_F20;
	sdl3ToArxKey[SDL_SCANCODE_F21] = Keyboard::Key_F21;
	sdl3ToArxKey[SDL_SCANCODE_F22] = Keyboard::Key_F22;
	sdl3ToArxKey[SDL_SCANCODE_F23] = Keyboard::Key_F23;
	sdl3ToArxKey[SDL_SCANCODE_F24] = Keyboard::Key_F24;
	sdl3ToArxKey[SDL_SCANCODE_NUMLOCKCLEAR] = Keyboard::Key_NumLock;
	sdl3ToArxKey[SDL_SCANCODE_CAPSLOCK] = Keyboard::Key_CapsLock;
	sdl3ToArxKey[SDL_SCANCODE_SCROLLLOCK] = Keyboard::Key_ScrollLock;
	sdl3ToArxKey[SDL_SCANCODE_RSHIFT] = Keyboard::Key_RightShift;
	sdl3ToArxKey[SDL_SCANCODE_LSHIFT] = Keyboard::Key_LeftShift;
	sdl3ToArxKey[SDL_SCANCODE_RCTRL] = Keyboard::Key_RightCtrl;
	sdl3ToArxKey[SDL_SCANCODE_LCTRL] = Keyboard::Key_LeftCtrl;
	sdl3ToArxKey[SDL_SCANCODE_RALT] = Keyboard::Key_RightAlt;
	sdl3ToArxKey[SDL_SCANCODE_LALT] = Keyboard::Key_LeftAlt;
	sdl3ToArxKey[SDL_SCANCODE_RGUI] = Keyboard::Key_RightWin;
	sdl3ToArxKey[SDL_SCANCODE_LGUI] = Keyboard::Key_LeftWin;
	sdl3ToArxKey[SDL_SCANCODE_MODE] = Keyboard::Key_RightAlt;
	sdl3ToArxKey[SDL_SCANCODE_APPLICATION] = Keyboard::Key_Apps;
	sdl3ToArxKey[SDL_SCANCODE_PRINTSCREEN] = Keyboard::Key_PrintScreen;
	sdl3ToArxKey[SDL_SCANCODE_EXECUTE] = Keyboard::Key_Execute;
	sdl3ToArxKey[SDL_SCANCODE_HELP] = Keyboard::Key_Help;
	sdl3ToArxKey[SDL_SCANCODE_MENU] = Keyboard::Key_Menu;
	sdl3ToArxKey[SDL_SCANCODE_SELECT] = Keyboard::Key_Select;
	sdl3ToArxKey[SDL_SCANCODE_STOP] = Keyboard::Key_Stop;
	sdl3ToArxKey[SDL_SCANCODE_AGAIN] = Keyboard::Key_Redo;
	sdl3ToArxKey[SDL_SCANCODE_UNDO] = Keyboard::Key_Undo;
	sdl3ToArxKey[SDL_SCANCODE_CUT] = Keyboard::Key_Cut;
	sdl3ToArxKey[SDL_SCANCODE_COPY] = Keyboard::Key_Copy;
	sdl3ToArxKey[SDL_SCANCODE_PASTE] = Keyboard::Key_Paste;
	sdl3ToArxKey[SDL_SCANCODE_FIND] = Keyboard::Key_Find;
	sdl3ToArxKey[SDL_SCANCODE_MUTE] = Keyboard::Key_Mute;
	sdl3ToArxKey[SDL_SCANCODE_VOLUMEUP] = Keyboard::Key_VolumeUp;
	sdl3ToArxKey[SDL_SCANCODE_VOLUMEDOWN] = Keyboard::Key_VolumeDown;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL1] = Keyboard::Key_International1;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL2] = Keyboard::Key_International2;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL3] = Keyboard::Key_International3;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL4] = Keyboard::Key_International4;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL5] = Keyboard::Key_International5;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL6] = Keyboard::Key_International6;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL7] = Keyboard::Key_International7;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL8] = Keyboard::Key_International8;
	sdl3ToArxKey[SDL_SCANCODE_INTERNATIONAL9] = Keyboard::Key_International9;
	sdl3ToArxKey[SDL_SCANCODE_LANG1] = Keyboard::Key_Lang1;
	sdl3ToArxKey[SDL_SCANCODE_LANG2] = Keyboard::Key_Lang2;
	sdl3ToArxKey[SDL_SCANCODE_LANG3] = Keyboard::Key_Lang3;
	sdl3ToArxKey[SDL_SCANCODE_LANG4] = Keyboard::Key_Lang4;
	sdl3ToArxKey[SDL_SCANCODE_LANG5] = Keyboard::Key_Lang5;
	sdl3ToArxKey[SDL_SCANCODE_LANG6] = Keyboard::Key_Lang6;
	sdl3ToArxKey[SDL_SCANCODE_LANG7] = Keyboard::Key_Lang7;
	sdl3ToArxKey[SDL_SCANCODE_LANG8] = Keyboard::Key_Lang8;
	sdl3ToArxKey[SDL_SCANCODE_LANG9] = Keyboard::Key_Lang9;
	sdl3ToArxKey[SDL_SCANCODE_ALTERASE] = Keyboard::Key_AltErase;
	sdl3ToArxKey[SDL_SCANCODE_SYSREQ] = Keyboard::Key_SysReq;
	sdl3ToArxKey[SDL_SCANCODE_CANCEL] = Keyboard::Key_Cancel;
	sdl3ToArxKey[SDL_SCANCODE_CLEAR] = Keyboard::Key_Clear;
	sdl3ToArxKey[SDL_SCANCODE_PRIOR] = Keyboard::Key_Prior;
	sdl3ToArxKey[SDL_SCANCODE_RETURN2] = Keyboard::Key_Return2;
	sdl3ToArxKey[SDL_SCANCODE_SEPARATOR] = Keyboard::Key_Separator;
	sdl3ToArxKey[SDL_SCANCODE_OUT] = Keyboard::Key_Out;
	sdl3ToArxKey[SDL_SCANCODE_OPER] = Keyboard::Key_Oper;
	sdl3ToArxKey[SDL_SCANCODE_CLEARAGAIN] = Keyboard::Key_ClearAgain;
	sdl3ToArxKey[SDL_SCANCODE_CRSEL] = Keyboard::Key_CrSel;
	sdl3ToArxKey[SDL_SCANCODE_EXSEL] = Keyboard::Key_ExSel;
	sdl3ToArxKey[SDL_SCANCODE_THOUSANDSSEPARATOR] = Keyboard::Key_ThousandsSeparator;
	sdl3ToArxKey[SDL_SCANCODE_DECIMALSEPARATOR] = Keyboard::Key_DecimalSeparator;
	sdl3ToArxKey[SDL_SCANCODE_CURRENCYUNIT] = Keyboard::Key_CurrencyUnit;
	sdl3ToArxKey[SDL_SCANCODE_CURRENCYSUBUNIT] = Keyboard::Key_CurrencySubUnit;
	sdl3ToArxKey[SDL_SCANCODE_MEDIA_NEXT_TRACK] = Keyboard::Key_AudioNext;
	sdl3ToArxKey[SDL_SCANCODE_MEDIA_PREVIOUS_TRACK] = Keyboard::Key_AudioPrev;
	sdl3ToArxKey[SDL_SCANCODE_MEDIA_STOP] = Keyboard::Key_AudioStop;
	sdl3ToArxKey[SDL_SCANCODE_MEDIA_PLAY] = Keyboard::Key_AudioPlay;
	sdl3ToArxKey[SDL_SCANCODE_MEDIA_SELECT] = Keyboard::Key_Media;
	sdl3ToArxKey[SDL_SCANCODE_AC_SEARCH] = Keyboard::Key_ACSearch;
	sdl3ToArxKey[SDL_SCANCODE_AC_HOME] = Keyboard::Key_ACHome;
	sdl3ToArxKey[SDL_SCANCODE_AC_BACK] = Keyboard::Key_ACBack;
	sdl3ToArxKey[SDL_SCANCODE_AC_FORWARD] = Keyboard::Key_ACForward;
	sdl3ToArxKey[SDL_SCANCODE_AC_STOP] = Keyboard::Key_ACStop;
	sdl3ToArxKey[SDL_SCANCODE_AC_REFRESH] = Keyboard::Key_ACRefresh;
	sdl3ToArxKey[SDL_SCANCODE_AC_BOOKMARKS] = Keyboard::Key_ACBookmarks;
	
	std::fill_n(sdl3ToArxButton, std::size(sdl3ToArxButton), Mouse::Button_Invalid);
	
	static_assert(9 < ARRAY_SIZE(sdl3ToArxButton), "array size mismatch");
	sdl3ToArxButton[8] = Mouse::Button_5;
	sdl3ToArxButton[9] = Mouse::Button_6;
	
	static_assert(SDL_BUTTON_LEFT < ARRAY_SIZE(sdl3ToArxButton), "array size mismatch");
	sdl3ToArxButton[SDL_BUTTON_LEFT] = Mouse::Button_0;
	static_assert(SDL_BUTTON_MIDDLE < ARRAY_SIZE(sdl3ToArxButton), "array size mismatch");
	sdl3ToArxButton[SDL_BUTTON_MIDDLE] = Mouse::Button_2;
	static_assert(SDL_BUTTON_RIGHT < ARRAY_SIZE(sdl3ToArxButton), "array size mismatch");
	sdl3ToArxButton[SDL_BUTTON_RIGHT] = Mouse::Button_1;
	static_assert(SDL_BUTTON_X1 < ARRAY_SIZE(sdl3ToArxButton), "array size mismatch");
	sdl3ToArxButton[SDL_BUTTON_X1] = Mouse::Button_3;
	static_assert(SDL_BUTTON_X2 < ARRAY_SIZE(sdl3ToArxButton), "array size mismatch");
	sdl3ToArxButton[SDL_BUTTON_X2] = Mouse::Button_4;
	
	std::fill_n(keyStates, std::size(keyStates), false);
	std::fill_n(gamepadKeyStates, std::size(gamepadKeyStates), false);
	std::fill_n(clickCount, std::size(clickCount), 0);
	std::fill_n(unclickCount, std::size(unclickCount), 0);
	std::fill_n(currentClickCount, std::size(currentClickCount), 0);
	std::fill_n(currentUnclickCount, std::size(currentUnclickCount), 0);
	
	openFirstAvailableGamepad();
	
}

SDL3InputBackend::~SDL3InputBackend() {
	closeGamepad();
}

void SDL3InputBackend::openFirstAvailableGamepad() {
	if(m_gamepad || !SDL_WasInit(SDL_INIT_GAMEPAD)) {
		return;
	}
	int count = 0;
	SDL_JoystickID * ids = SDL_GetGamepads(&count);
	if(ids) {
		for(int i = 0; i < count; i++) {
			SDL_Gamepad * pad = SDL_OpenGamepad(ids[i]);
			if(pad) {
				m_gamepad = pad;
				m_gamepadId = ids[i];
				const char * name = SDL_GetGamepadName(pad);
				LogInfo << "Connected SDL3 gamepad: " << (name ? name : "Unknown Gamepad");
				break;
			}
		}
		SDL_free(ids);
	}
}

void SDL3InputBackend::closeGamepad() {
	if(m_gamepad) {
		SDL_CloseGamepad(m_gamepad);
		m_gamepad = nullptr;
		m_gamepadId = 0;
	}
	m_gamepadActive = false;
	m_gamepadWheelHeld = false;
	m_gamepadWheelAxis = Vec2f(0.f);
	m_gamepadWheelPrecastPressed = false;
	m_gamepadWheelPageDelta = 0;
	std::fill_n(gamepadKeyStates, std::size(gamepadKeyStates), false);
}

void SDL3InputBackend::setGamepadVirtualButton(Mouse::Button btn, bool down, bool & prevState) {
	if(down == prevState) {
		return;
	}
	prevState = down;
	const size_t i = btn - Mouse::ButtonBase;
	if(down) {
		clickCount[i]++;
	} else {
		unclickCount[i]++;
	}
}

void SDL3InputBackend::updateGamepad(float dtSec) {
	std::fill_n(gamepadKeyStates, std::size(gamepadKeyStates), false);
	if(!m_gamepad) {
		return;
	}
	
	auto axisNorm = [&](SDL_GamepadAxis axis) -> float {
		return float(SDL_GetGamepadAxis(m_gamepad, axis)) / 32767.f;
	};
	auto btn = [&](SDL_GamepadButton b) -> bool {
		return SDL_GetGamepadButton(m_gamepad, b);
	};
	
	const Vec2f leftRaw(axisNorm(SDL_GAMEPAD_AXIS_LEFTX), axisNorm(SDL_GAMEPAD_AXIS_LEFTY));
	const Vec2f rightRaw(axisNorm(SDL_GAMEPAD_AXIS_RIGHTX), axisNorm(SDL_GAMEPAD_AXIS_RIGHTY));
	const Vec2f left = gamepad_math::applyRadialDeadzone(leftRaw, 0.20f, 0.94f, 1.35f);
	const Vec2f right = gamepad_math::applyRadialDeadzone(rightRaw, 0.16f, 0.94f, 1.65f);
	const float lt = glm::clamp(axisNorm(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0.f, 1.f);
	const float rt = glm::clamp(axisNorm(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0.f, 1.f);
	
	const bool lb = btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
	const bool rb = btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
	const bool bSouth = btn(SDL_GAMEPAD_BUTTON_SOUTH);
	const bool bEast = btn(SDL_GAMEPAD_BUTTON_EAST);
	const bool bWest = btn(SDL_GAMEPAD_BUTTON_WEST);
	const bool bNorth = btn(SDL_GAMEPAD_BUTTON_NORTH);
	const bool bStart = btn(SDL_GAMEPAD_BUTTON_START);
	const bool bBack = btn(SDL_GAMEPAD_BUTTON_BACK);
	const bool bL3 = btn(SDL_GAMEPAD_BUTTON_LEFT_STICK);
	const bool bR3 = btn(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
	const bool dUp = btn(SDL_GAMEPAD_BUTTON_DPAD_UP);
	const bool dDown = btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
	const bool dLeft = btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
	const bool dRight = btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
	
	const bool anyInput = (glm::dot(left, left) > 0.001f || glm::dot(right, right) > 0.001f
	                       || lt > 0.15f || rt > 0.15f
	                       || lb || rb || bSouth || bEast || bWest || bNorth
	                       || bStart || bBack || bL3 || bR3 || dUp || dDown || dLeft || dRight);
	if(anyInput) {
		m_gamepadActive = true;
	}
	
	m_gamepadWheelHeld = lb;
	if(m_gamepadWheelHeld) {
		// While Magic Wheel is held, right stick (or left stick fallback) picks the spell slice
		m_gamepadWheelAxis = (glm::dot(right, right) >= glm::dot(left, left)) ? right : left;
	} else {
		m_gamepadWheelAxis = Vec2f(0.f);
	}
	
	auto setKey = [&](Keyboard::Key k, bool pressed) {
		gamepadKeyStates[k - Keyboard::KeyBase] = pressed;
	};
	
	// Left stick -> WASD locomotion (paused while aiming wheel with left stick)
	if(!m_gamepadWheelHeld) {
		setKey(Keyboard::Key_W, left.y < -0.22f);
		setKey(Keyboard::Key_S, left.y > 0.22f);
		setKey(Keyboard::Key_A, left.x < -0.22f);
		setKey(Keyboard::Key_D, left.x > 0.22f);
	}
	
	// Right stick -> smooth FPS camera look in relative mode, or virtual cursor in menus/inventory
	if(!m_gamepadWheelHeld && glm::dot(right, right) > 1e-5f) {
		if(m_mouseRelativeMode) {
			const Vec2f camDelta = gamepad_math::computeGamepadCameraDelta(right, dtSec, 940.f, 700.f);
			cursorRelAccum += camDelta;
		} else if(m_window) {
			const Vec2i winSize = m_window->getSize();
			const float cursorSpeed = std::max(640.f, float(winSize.x) * 0.52f);
			m_gpCursorFrac += right * (cursorSpeed * dtSec);
			const int dx = int(std::trunc(m_gpCursorFrac.x));
			const int dy = int(std::trunc(m_gpCursorFrac.y));
			if(dx != 0 || dy != 0) {
				m_gpCursorFrac.x -= float(dx);
				m_gpCursorFrac.y -= float(dy);
				const int nx = glm::clamp(int(cursorAbs.x) + dx, 0, std::max<int>(0, int(winSize.x) - 1));
				const int ny = glm::clamp(int(cursorAbs.y) + dy, 0, std::max<int>(0, int(winSize.y) - 1));
				setAbsoluteMouseCoords(nx, ny);
				cursorInWindow = true;
			}
		}
	}
	
	// Triggers & mouse-click bindings
	setGamepadVirtualButton(Mouse::Button_0, rt > 0.38f, m_gpRtDown);
	if(m_mouseRelativeMode) {
		// In mouselook / combat: South = Jump, East = Crouch, LT = Parry, West = Kick/Use
		setKey(Keyboard::Key_Spacebar, bSouth && !m_gamepadWheelHeld);
		setKey(Keyboard::Key_C, bEast && !m_gamepadWheelHeld);
		setKey(Keyboard::Key_F, bWest && !m_gamepadWheelHeld);
		setKey(Keyboard::Key_V, lt > 0.38f && !m_gamepadWheelHeld);
		setGamepadVirtualButton(Mouse::Button_0, false, m_gpSouthClickDown);
		setGamepadVirtualButton(Mouse::Button_1, false, m_gpLtDown);
	} else {
		// In menus / inventory / free cursor: South = Left Click, LT = Right Click, East = Escape, West = Sort [R]
		setGamepadVirtualButton(Mouse::Button_0, bSouth && !m_gamepadWheelHeld, m_gpSouthClickDown);
		setGamepadVirtualButton(Mouse::Button_1, lt > 0.38f && !m_gamepadWheelHeld, m_gpLtDown);
		setKey(Keyboard::Key_Escape, bEast && !m_gamepadWheelHeld);
		setKey(Keyboard::Key_R, bWest && !m_gamepadWheelHeld);
	}
	
	// R3 toggles mouselook / free-cursor cleanly for looting & inventory on couch/Deck
	setGamepadVirtualButton(Mouse::Button_1, bR3, m_gpR3ClickDown);
	
	// Universal gameplay buttons
	setKey(Keyboard::Key_Tab, rb && !m_gamepadWheelHeld);       // Draw / Sheathe Weapon
	setKey(Keyboard::Key_T, bNorth && !m_gamepadWheelHeld);     // Torch
	setKey(Keyboard::Key_LeftAlt, bL3 && !m_gamepadWheelHeld);  // [Alt] Loot Highlight
	setKey(Keyboard::Key_I, bBack && !m_gamepadWheelHeld);      // Inventory
	if(bStart) {
		setKey(Keyboard::Key_Escape, true);                     // Pause Menu
	}
	if(!m_gamepadWheelHeld) {
		setKey(Keyboard::Key_1, dUp);                           // Precast 1
		setKey(Keyboard::Key_2, dLeft);                         // Precast 2
		setKey(Keyboard::Key_3, dRight);                        // Precast 3
		setKey(Keyboard::Key_H, dDown);                         // Drink Health Potion
	}
}

bool SDL3InputBackend::consumeGamepadWheelPrecastPress() {
	const bool v = m_gamepadWheelPrecastPressed;
	m_gamepadWheelPrecastPressed = false;
	return v;
}

int SDL3InputBackend::consumeGamepadWheelPageDelta() {
	const int d = m_gamepadWheelPageDelta;
	m_gamepadWheelPageDelta = 0;
	return d;
}

void SDL3InputBackend::rumbleGamepad(float lowFreq, float highFreq, u32 durationMs) {
	if(!m_gamepad || !m_gamepadActive) {
		return;
	}
	const Uint16 low = Uint16(glm::clamp(lowFreq, 0.f, 1.f) * 65535.f);
	const Uint16 high = Uint16(glm::clamp(highFreq, 0.f, 1.f) * 65535.f);
	SDL_RumbleGamepad(m_gamepad, low, high, durationMs);
}

bool SDL3InputBackend::update() {
	
	const Uint64 nowNs = SDL_GetTicksNS();
	const float dtSec = glm::clamp(float(double(nowNs - m_lastUpdateNs) * 1e-9), 0.f, 0.05f);
	m_lastUpdateNs = nowNs;
	
	updateGamepad(dtSec);
	
	int wheelInt = int(std::trunc(wheelAccum));
	currentWheel = wheelInt;
	wheelAccum -= float(wheelInt);
	
	std::copy(clickCount, clickCount + std::size(clickCount), currentClickCount);
	std::copy(unclickCount, unclickCount + std::size(unclickCount), currentUnclickCount);
	
	cursorRelFloat = cursorRelAccum;
	int relX = int(std::trunc(cursorRelAccum.x));
	int relY = int(std::trunc(cursorRelAccum.y));
	cursorRel = Vec2i(relX, relY);
	cursorRelAccum = Vec2f(0.f);
	
	std::fill_n(clickCount, std::size(clickCount), 0);
	std::fill_n(unclickCount, std::size(unclickCount), 0);
	
	return true;
}

bool SDL3InputBackend::setMouseMode(Mouse::Mode mode) {
	
	m_mouseRelativeMode = (mode == Mouse::Relative);
	if(SDL_SetWindowRelativeMouseMode(m_window->m_window, m_mouseRelativeMode)) {
		return true;
	}
	
	LogWarning << "Could not set relative mouse mode: " << SDL_GetError();
	return false;
}

bool SDL3InputBackend::getAbsoluteMouseCoords(int & absX, int & absY) const {
	absX = cursorAbs.x;
	absY = cursorAbs.y;
	return cursorInWindow;
}

void SDL3InputBackend::setAbsoluteMouseCoords(int absX, int absY) {
	cursorAbs = Vec2i(absX, absY);
	Vec2f scale = m_window->getPixelScale();
	SDL_WarpMouseInWindow(m_window->m_window, float(absX) / scale.x, float(absY) / scale.y);
}

void SDL3InputBackend::getRelativeMouseCoords(int & relX, int & relY, int & wheelDir) const {
	relX = cursorRel.x;
	relY = cursorRel.y;
	wheelDir = currentWheel;
}

void SDL3InputBackend::getRelativeMouseCoordsFloat(float & relX, float & relY, int & wheelDir) const {
	relX = cursorRelFloat.x;
	relY = cursorRelFloat.y;
	wheelDir = currentWheel;
}

void SDL3InputBackend::getMouseButtonClickCount(int buttonId, int & numClick, int & numUnClick) const {
	arx_assert(buttonId >= Mouse::ButtonBase && buttonId < Mouse::ButtonMax);
	size_t i = buttonId - Mouse::ButtonBase;
	numClick = int(currentClickCount[i]);
	numUnClick = int(currentUnclickCount[i]);
}

bool SDL3InputBackend::isKeyboardKeyPressed(int keyId) const {
	arx_assert(keyId >= Keyboard::KeyBase && keyId < Keyboard::KeyMax);
	const size_t idx = size_t(keyId - Keyboard::KeyBase);
	return keyStates[idx] || gamepadKeyStates[idx];
}

void SDL3InputBackend::startTextInput(const Rect & box, TextInputHandler * handler) {
	Vec2f scale = m_window->getPixelScale();
	SDL_Rect rect;
	rect.x = int(std::lround(float(box.left) / scale.x));
	rect.y = int(std::lround(float(box.top) / scale.y));
	rect.w = int(std::lround(float(box.width()) / scale.x));
	rect.h = int(std::lround(float(box.height()) / scale.y));
	SDL_SetTextInputArea(m_window->m_window, &rect, 0);
	if(!m_textHandler) {
		SDL_StartTextInput(m_window->m_window);
	} else if(handler != m_textHandler && !m_editText.empty()) {
		m_textHandler->editingText({ }, 0, 0);
		handler->editingText(m_editText, m_editCursorPos, m_editCursorLength);
	}
	m_textHandler = handler;
}

void SDL3InputBackend::stopTextInput() {
	if(m_textHandler) {
		if(!m_editText.empty()) {
			m_textHandler->editingText({ }, 0, 0);
			m_editText.clear();
		}
		SDL_StopTextInput(m_window->m_window);
	}
	m_textHandler = nullptr;
}

std::string SDL3InputBackend::getKeyName(Keyboard::Key key) const {
	
	arx_assert(key >= Keyboard::KeyBase && key < Keyboard::KeyMax);
	
	for(size_t i = 0; i < std::size(sdl3ToArxKey); i++) {
		if(sdl3ToArxKey[i] == key) {
			SDL_Keycode keycode = SDL_GetKeyFromScancode(SDL_Scancode(i), SDL_KMOD_NONE, false);
			const char * name = SDL_GetKeyName(keycode);
			if(!name || name[0] == '\0') {
				name = SDL_GetScancodeName(SDL_Scancode(i));
			}
			return name ? std::string(name) : std::string();
		}
	}
	
	return std::string();
}

void SDL3InputBackend::onEvent(const SDL_Event & event) {
	
	switch(event.type) {
		
		case SDL_EVENT_WINDOW_MOUSE_ENTER: {
			cursorInWindow = true;
			break;
		}
		
		case SDL_EVENT_WINDOW_MOUSE_LEAVE: {
			cursorInWindow = false;
			break;
		}
		
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP: {
			m_gamepadActive = false;
			SDL_Scancode key = event.key.scancode;
			if(size_t(key) < std::size(sdl3ToArxKey) && sdl3ToArxKey[size_t(key)] != Keyboard::Key_Invalid) {
				Keyboard::Key arxkey = sdl3ToArxKey[size_t(key)];
				if(m_textHandler && event.key.down) {
					KeyModifiers mod;
					mod.shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
					mod.control = (event.key.mod & SDL_KMOD_CTRL) != 0;
					mod.alt = (event.key.mod & SDL_KMOD_ALT) != 0;
					mod.gui = (event.key.mod & SDL_KMOD_GUI) != 0;
					mod.num = (event.key.mod & SDL_KMOD_NUM) != 0;
					if(m_textHandler->keyPressed(arxkey, mod)) {
						break;
					}
				}
				keyStates[arxkey - Keyboard::KeyBase] = event.key.down;
			} else {
				LogWarning << "Unmapped SDL3 key: " << int(key) << " = " << SDL_GetScancodeName(key);
			}
			break;
		}
		
		case SDL_EVENT_TEXT_INPUT: {
			if(m_textHandler && event.text.text) {
				m_editText.clear();
				m_textHandler->newText(event.text.text);
			}
			break;
		}
		
		case SDL_EVENT_TEXT_EDITING: {
			if(m_textHandler && event.edit.text) {
				m_editText = event.edit.text;
				m_editCursorPos = glm::clamp(size_t(std::max(0, int(event.edit.start))), size_t(0), m_editText.size());
				m_editCursorLength = glm::clamp(size_t(std::max(0, int(event.edit.length))), size_t(0), m_editText.size() - m_editCursorPos);
				m_textHandler->editingText(m_editText, m_editCursorPos, m_editCursorLength);
			}
			break;
		}
		
		case SDL_EVENT_DROP_TEXT: {
			if(m_textHandler && event.drop.data) {
				m_textHandler->droppedText(event.drop.data);
			}
			break;
		}
		
		case SDL_EVENT_MOUSE_MOTION: {
			Vec2f scale = m_window->getPixelScale();
			cursorAbs = Vec2i(int(std::lround(event.motion.x * scale.x)),
			                  int(std::lround(event.motion.y * scale.y)));
			cursorRelAccum += Vec2f(event.motion.xrel, event.motion.yrel);
			cursorInWindow = true;
			break;
		}
		
		case SDL_EVENT_MOUSE_WHEEL: {
			wheelAccum += event.wheel.y;
			break;
		}
		
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP: {
			m_gamepadActive = false;
			Uint8 button = event.button.button;
			if(button < std::size(sdl3ToArxButton) && sdl3ToArxButton[button] != Mouse::Button_Invalid) {
				size_t i = sdl3ToArxButton[button] - Mouse::ButtonBase;
				if(event.button.down) {
					clickCount[i]++;
				} else {
					unclickCount[i]++;
				}
			} else if(button != 0) {
				LogWarning << "Unmapped SDL3 mouse button: " << int(button);
			}
			break;
		}
		
		case SDL_EVENT_GAMEPAD_ADDED: {
			if(!m_gamepad) {
				SDL_Gamepad * pad = SDL_OpenGamepad(event.gdevice.which);
				if(pad) {
					m_gamepad = pad;
					m_gamepadId = event.gdevice.which;
					const char * name = SDL_GetGamepadName(pad);
					LogInfo << "Hot-plugged SDL3 gamepad: " << (name ? name : "Unknown Gamepad");
				}
			}
			break;
		}
		
		case SDL_EVENT_GAMEPAD_REMOVED: {
			if(m_gamepad && event.gdevice.which == m_gamepadId) {
				LogInfo << "Disconnected SDL3 gamepad";
				closeGamepad();
				openFirstAvailableGamepad();
			}
			break;
		}
		
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
			m_gamepadActive = true;
			if(m_gamepadWheelHeld) {
				if(event.gbutton.button == SDL_GAMEPAD_BUTTON_WEST) {
					m_gamepadWheelPrecastPressed = true;
				} else if(event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
					m_gamepadWheelPageDelta += 1;
				} else if(event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_LEFT) {
					m_gamepadWheelPageDelta -= 1;
				}
			}
			break;
		}
		
		default: break;
	}
	
}
