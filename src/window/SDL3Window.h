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

#ifndef ARX_WINDOW_SDL3WINDOW_H
#define ARX_WINDOW_SDL3WINDOW_H

#include <SDL3/SDL.h>

#include "math/Vector.h"
#include "platform/Platform.h"
#include "window/RenderWindow.h"

class SDL3InputBackend;
class SDLGpuRenderer;

class SDL3Window final : public RenderWindow {
	
public:
	
	SDL3Window();
	~SDL3Window() override;
	
	bool initializeFramework() override;
	void setTitle(const std::string & title) override;
	bool setVSync(int vsync) override;
	void setFullscreenMode(const DisplayMode & mode) override;
	void setWindowSize(const Vec2i & size) override;
	bool setGamma(float gamma = 1.f) override;
	bool initialize() override;
	void processEvents(bool waitForEvent) override;
	
	void showFrame() override;
	
	void hide() override;
	
	void setMinimizeOnFocusLost(bool enabled) override;
	MinimizeSetting willMinimizeOnFocusLost() override;
	
	std::string getClipboardText() override;
	void setClipboardText(const std::string & text) override;
	
	void allowScreensaver(bool allowed) override;
	
	InputBackend * getInputBackend() override;
	
	Vec2f getPixelScale() const { return m_pixelScale; }
	SDL_Window * getSDLWindow() const { return m_window; }
	
private:
	
	bool initializeSDLGpu();
	int createWindowAndGLContext(const char * profile);
	
	void changeMode(DisplayMode mode, bool fullscreen);
	void updateSize(bool force = false);
	
	static bool SDLCALL eventFilter(void * userdata, SDL_Event * event);
	
	SDL_Window * m_window;
	SDL_GLContext m_glcontext;
	SDLGpuRenderer * m_gpuRenderer;
	
	SDL3InputBackend * m_input;
	
	MinimizeSetting m_minimizeOnFocusLost;
	MinimizeSetting m_allowScreensaver;
	
	float m_gamma;
	Vec2f m_pixelScale;
	
	static SDL3Window * s_mainWindow;
	
	friend class SDL3InputBackend;
};

#endif // ARX_WINDOW_SDL3WINDOW_H
