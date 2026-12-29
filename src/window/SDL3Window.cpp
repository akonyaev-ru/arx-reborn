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

#include "window/SDL3Window.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

#include "Configure.h"

#include <boost/algorithm/string/predicate.hpp>

#include "platform/Platform.h"

#if ARX_PLATFORM == ARX_PLATFORM_WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include "core/Benchmark.h"
#include "core/Config.h"
#include "core/Version.h"
#include "gui/Credits.h"
#include "graphics/opengl/GLDebug.h"
#include "graphics/opengl/OpenGLRenderer.h"
#include "graphics/sdlgpu/SDLGpuRenderer.h"
#include "input/SDL3InputBackend.h"
#include "io/log/Logger.h"
#include "math/Rectangle.h"
#include "platform/CrashHandler.h"
#include "platform/Environment.h"
#include "platform/ProgramOptions.h"
#include "platform/WindowsUtils.h"
#include "platform/profiler/Profiler.h"

static std::string g_rendererOverride;

static void setRendererOverride(std::string renderer) {
	g_rendererOverride = std::move(renderer);
}

ARX_PROGRAM_OPTION_ARG("renderer", "", "Override video renderer (SDL_GPU, OpenGL)", &setRendererOverride, "NAME")

SDL3Window * SDL3Window::s_mainWindow = nullptr;

SDL3Window::SDL3Window()
	: m_window(nullptr)
	, m_glcontext(nullptr)
	, m_gpuRenderer(nullptr)
	, m_input(nullptr)
	, m_minimizeOnFocusLost(AlwaysEnabled)
	, m_allowScreensaver(AlwaysDisabled)
	, m_gamma(1.f)
	, m_pixelScale(1.f, 1.f)
{
	const std::string & selected = g_rendererOverride.empty() ? config.video.renderer : g_rendererOverride;
	bool wantGpu = (selected == "auto")
	               || (selected == "SDL_GPU")
	               || (selected == "Metal")
	               || (selected == "Vulkan")
	               || (selected == "D3D12");
	if(wantGpu) {
		m_gpuRenderer = new SDLGpuRenderer(nullptr);
		m_renderer = m_gpuRenderer;
	} else {
		m_renderer = new OpenGLRenderer;
	}
}

SDL3Window::~SDL3Window() {
	
	delete m_input;
	
	m_gpuRenderer = nullptr;
	if(m_renderer) {
		delete m_renderer, m_renderer = nullptr;
	}
	
	if(m_glcontext) {
		SDL_GL_DestroyContext(m_glcontext);
		m_glcontext = nullptr;
	}
	
	if(m_window) {
		SDL_DestroyWindow(m_window);
		m_window = nullptr;
	}
	
	if(s_mainWindow) {
		SDL_Quit();
		s_mainWindow = nullptr;
	}
	
}

static Window::MinimizeSetting getInitialSDL3Setting(const char * hint, Window::MinimizeSetting def) {
	const char * setting = SDL_GetHint(hint);
	if(!setting) {
		return def;
	}
	return (*setting == '0') ? Window::AlwaysDisabled : Window::AlwaysEnabled;
}

bool SDL3Window::initializeFramework() {
	
	#if defined(ARX_DEBUG)
	SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
	#endif
	
	SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
	#if ARX_PLATFORM == ARX_PLATFORM_MACOS
	if(!SDL_getenv("SDL_VIDEO_MAC_FULLSCREEN_SPACES")) {
		SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "0");
	}
	#endif
	
	m_minimizeOnFocusLost = getInitialSDL3Setting(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, Enabled);
	m_allowScreensaver = getInitialSDL3Setting(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, Disabled);
	
	arx_assert_msg(s_mainWindow == nullptr, "SDL3Window currently expects a single main window");
	arx_assert(m_displayModes.empty());
	
	const char * headerVersion = ARX_STR(SDL_MAJOR_VERSION) "." ARX_STR(SDL_MINOR_VERSION)
	                             "." ARX_STR(SDL_MICRO_VERSION);
	CrashHandler::setVariable("SDL version (headers)", headerVersion);
	
	SDL_SetAppMetadata(arx_name.c_str(), arx_version.c_str(), "org.arxreborn.arx");
	
	if(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
		LogWarning << "SDL3 init with gamepad failed (" << SDL_GetError() << "), retrying video-only";
		if(!SDL_Init(SDL_INIT_VIDEO)) {
			LogError << "Failed to initialize SDL3: " << SDL_GetError();
			return false;
		}
	}
	
	int ver = SDL_GetVersion();
	std::ostringstream runtimeVersion;
	runtimeVersion << SDL_VERSIONNUM_MAJOR(ver) << '.'
	               << SDL_VERSIONNUM_MINOR(ver) << '.'
	               << SDL_VERSIONNUM_MICRO(ver);
	LogInfo << "Using SDL3 " << runtimeVersion.str();
	CrashHandler::setVariable("SDL version (runtime)", runtimeVersion.str());
	credits::setLibraryCredits("windowing", "SDL " + runtimeVersion.str());
	
	int ndisplays = 0;
	SDL_DisplayID * displays = SDL_GetDisplays(&ndisplays);
	if(displays) {
		for(int d = 0; d < ndisplays; d++) {
			int nmodes = 0;
			SDL_DisplayMode ** modes = SDL_GetFullscreenDisplayModes(displays[d], &nmodes);
			if(modes) {
				for(int i = 0; i < nmodes; i++) {
					if(modes[i]) {
						int pw = int(std::lround(modes[i]->w * modes[i]->pixel_density));
						int ph = int(std::lround(modes[i]->h * modes[i]->pixel_density));
						int hz = int(std::lround(modes[i]->refresh_rate));
						m_displayModes.emplace_back(Vec2i(pw, ph), hz);
					}
				}
				SDL_free(modes);
			}
			const SDL_DisplayMode * desktop = SDL_GetDesktopDisplayMode(displays[d]);
			if(desktop) {
				int pw = int(std::lround(desktop->w * desktop->pixel_density));
				int ph = int(std::lround(desktop->h * desktop->pixel_density));
				int hz = int(std::lround(desktop->refresh_rate));
				m_displayModes.emplace_back(Vec2i(pw, ph), hz);
			}
		}
		SDL_free(displays);
	}
	
	std::sort(m_displayModes.begin(), m_displayModes.end());
	m_displayModes.erase(std::unique(m_displayModes.begin(), m_displayModes.end()),
	                     m_displayModes.end());
	
	s_mainWindow = this;
	
	SDL_SetEventFilter(eventFilter, nullptr);
	
	return true;
}

bool SDL3Window::initializeSDLGpu() {
	
	SDL_WindowFlags windowFlags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN
	                              | SDL_WINDOW_HIGH_PIXEL_DENSITY;
	if(m_fullscreen) {
		windowFlags |= SDL_WINDOW_FULLSCREEN;
	}
	
	int initW = (m_mode.resolution.x > 0) ? m_mode.resolution.x : 1280;
	int initH = (m_mode.resolution.y > 0) ? m_mode.resolution.y : 720;
	
	m_window = SDL_CreateWindow(m_title.c_str(), initW, initH, windowFlags);
	if(!m_window) {
		LogError << "Could not create SDL_GPU window: " << SDL_GetError();
		return false;
	}
	
	if(m_fullscreen && m_mode.resolution == Vec2i(0)) {
		SDL_SetWindowFullscreenMode(m_window, nullptr);
	}
	
	arx_assert(m_gpuRenderer != nullptr);
	bool debugGpu = (gldebug::mode() == gldebug::Enabled);
	if(!m_gpuRenderer->createDevice(m_window, debugGpu)) {
		SDL_DestroyWindow(m_window);
		m_window = nullptr;
		return false;
	}
	
	return true;
}

int SDL3Window::createWindowAndGLContext(const char * profile) {
	
	SDL_WindowFlags windowFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN
	                              | SDL_WINDOW_HIGH_PIXEL_DENSITY;
	if(m_fullscreen) {
		windowFlags |= SDL_WINDOW_FULLSCREEN;
	}
	
	int initW = (m_mode.resolution.x > 0) ? m_mode.resolution.x : 1280;
	int initH = (m_mode.resolution.y > 0) ? m_mode.resolution.y : 720;
	
	for(int msaa = m_maxMSAALevel; true; msaa--) {
		bool lastTry = (msaa == 0);
		
		if(m_glcontext) {
			SDL_GL_DestroyContext(m_glcontext);
			m_glcontext = nullptr;
		}
		if(m_window) {
			SDL_DestroyWindow(m_window);
			m_window = nullptr;
		}
		
		SDL_ClearError();
		
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, msaa > 1 ? 1 : 0);
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, msaa > 1 ? msaa : 0);
		SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, msaa > 0 ? 24 : 16);
		SDL_GL_SetAttribute(SDL_GL_RED_SIZE,   msaa > 0 ? 8 : 3);
		SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, msaa > 0 ? 8 : 3);
		SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE,  msaa > 0 ? 8 : 2);
		
		m_window = SDL_CreateWindow(m_title.c_str(), initW, initH, windowFlags);
		if(!m_window) {
			if(lastTry) {
				LogError << "Could not create " << profile << " window: " << SDL_GetError();
				return 0;
			}
			continue;
		}
		
		if(m_fullscreen && m_mode.resolution == Vec2i(0)) {
			SDL_SetWindowFullscreenMode(m_window, nullptr);
		}
		
		m_glcontext = SDL_GL_CreateContext(m_window);
		if(!m_glcontext) {
			if(lastTry) {
				LogError << "Could not create " << profile << " context: " << SDL_GetError();
				return 0;
			}
			continue;
		}
		
		if(msaa > 1) {
			int msaaEnabled = 0, msaaValue = 0;
			SDL_GL_GetAttribute(SDL_GL_MULTISAMPLEBUFFERS, &msaaEnabled);
			SDL_GL_GetAttribute(SDL_GL_MULTISAMPLESAMPLES, &msaaValue);
			if(!msaaEnabled || msaaValue < msaa) {
				continue;
			}
		}
		
		GLint texunits = 0;
		typedef GLenum (GLAPIENTRY * glGetError_t)();
		glGetError_t glGetError_p = reinterpret_cast<glGetError_t>(SDL_GL_GetProcAddress("glGetError"));
		typedef void (GLAPIENTRY * glGetIntegerv_t)(GLenum pname, GLint * params);
		glGetIntegerv_t glGetIntegerv_p = reinterpret_cast<glGetIntegerv_t>(SDL_GL_GetProcAddress("glGetIntegerv"));
		if(glGetError_p && glGetIntegerv_p) {
			(void)glGetError_p();
			glGetIntegerv_p(GL_MAX_TEXTURE_UNITS, &texunits);
			if(glGetError_p() != GL_NO_ERROR) {
				texunits = 0;
			}
		}
		if(texunits < m_minTextureUnits) {
			if(lastTry) {
				typedef const GLubyte * (GLAPIENTRY * glGetString_t)(GLenum name);
				glGetString_t glGetString_p = reinterpret_cast<glGetString_t>(SDL_GL_GetProcAddress("glGetString"));
				const char * glVendor = nullptr;
				const char * glRenderer = nullptr;
				const char * glVersion = nullptr;
				if(glGetString_p) {
					glVendor = reinterpret_cast<const char *>(glGetString_p(GL_VENDOR));
					glRenderer = reinterpret_cast<const char *>(glGetString_p(GL_RENDERER));
					glVersion = reinterpret_cast<const char *>(glGetString_p(GL_VERSION));
				}
				if(!glVendor) glVendor = "(unknown)";
				if(!glRenderer) glRenderer = "(unknown)";
				const char * prefix = "OpenGL ";
				if(!glVersion) {
					glVersion = "(unknown)";
				} else if(boost::starts_with(glVersion, prefix)) {
					glVersion += std::strlen(prefix);
				}
				LogError << "Ignoring " << profile << " context version " << glVersion
				         << " - not enough texture units available: have " << texunits
				         << ", need at least " << m_minTextureUnits;
				LogError << " ├─ Vendor: " << glVendor;
				LogError << " └─ Device: " << glRenderer;
				return 0;
			}
			continue;
		}
		
		return std::max(msaa, 1);
	}
	
}

bool SDL3Window::initialize() {
	
	arx_assert(!m_displayModes.empty());
	
	const std::string & selectedRenderer = g_rendererOverride.empty() ? config.video.renderer : g_rendererOverride;
	bool autoRenderer = (selectedRenderer == "auto");
	
	bool usingGpu = false;
	if(m_gpuRenderer) {
		usingGpu = initializeSDLGpu();
		if(!usingGpu) {
			if(autoRenderer) {
				LogWarning << "SDL_GPU renderer unavailable (no Metal/Vulkan driver); falling back to OpenGL";
				delete m_gpuRenderer;
				m_gpuRenderer = nullptr;
				m_renderer = new OpenGLRenderer;
			} else {
				LogError << "Failed to initialize SDL_GPU renderer";
				return false;
			}
		}
	}
	
	int samples = 0;
	if(!usingGpu) {
		
		SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
		
		#if ARX_PLATFORM == ARX_PLATFORM_WIN32
		SDL_GL_SetAttribute(SDL_GL_ACCELERATED_VISUAL, 1);
		#endif
		
		gldebug::Mode debugMode = gldebug::mode();
		
		for(int api = 0; api < 2 && samples == 0; api++) {
			bool first = (api == 0);
			bool matched = false;
			
			if(samples == 0 && first == (autoRenderer || selectedRenderer == "OpenGL")) {
				matched = true;
				
				for(int type = 0; type < ((debugMode == gldebug::Enabled) ? 2 : 1) && samples == 0; type++) {
					int flags = 0;
					if(debugMode == gldebug::Enabled && type == 0) {
						flags |= SDL_GL_CONTEXT_DEBUG_FLAG;
					}
					SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, flags);
					
					if(debugMode == gldebug::NoError) {
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_NO_ERROR, 1);
						samples = createWindowAndGLContext("Desktop OpenGL");
					}
					if(samples == 0) {
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 1);
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
						SDL_GL_SetAttribute(SDL_GL_CONTEXT_NO_ERROR, 0);
						samples = createWindowAndGLContext("Desktop OpenGL");
					}
				}
			}
			
			#if ARX_HAVE_EPOXY
			if(samples == 0 && first == (autoRenderer || selectedRenderer == "OpenGL ES")) {
				matched = true;
				
				for(int type = 0; type < ((debugMode == gldebug::Enabled) ? 2 : 1) && samples == 0; type++) {
					int flags = 0;
					if(debugMode == gldebug::Enabled && type == 0) {
						flags |= SDL_GL_CONTEXT_DEBUG_FLAG;
					}
					SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, flags);
					SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
					SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 1);
					SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
					samples = createWindowAndGLContext("OpenGL ES");
				}
			}
			#endif
			
			if(first && !matched) {
				LogError << "Unknown renderer: " << config.video.renderer;
			}
		}
		
		if(samples == 0) {
			delete m_renderer, m_renderer = nullptr;
			return false;
		}
	}
	
	{
		const char * driver = SDL_GetCurrentVideoDriver();
		if(!driver) {
			driver = "(unknown)";
		}
		if(usingGpu) {
			LogInfo << "Window: " << driver << " backend:SDL_GPU(" << m_gpuRenderer->getBackendDriverName()
			        << ") hidpi:1";
		} else {
			int red = 0, green = 0, blue = 0, alpha = 0, depth = 0, doublebuffer = 0;
			SDL_GL_GetAttribute(SDL_GL_RED_SIZE, &red);
			SDL_GL_GetAttribute(SDL_GL_GREEN_SIZE, &green);
			SDL_GL_GetAttribute(SDL_GL_BLUE_SIZE, &blue);
			SDL_GL_GetAttribute(SDL_GL_ALPHA_SIZE, &alpha);
			SDL_GL_GetAttribute(SDL_GL_DEPTH_SIZE, &depth);
			SDL_GL_GetAttribute(SDL_GL_DOUBLEBUFFER, &doublebuffer);
			LogInfo << "Window: " << driver << " r:" << red << " g:" << green << " b:" << blue
			        << " a:" << alpha << " depth:" << depth << " aa:" << samples << "x"
			        << " doublebuffer:" << doublebuffer << " hidpi:1";
		}
	}
	
	u64 nativeWindow = 0;
	#if ARX_PLATFORM == ARX_PLATFORM_WIN32
	{
		SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
		HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
		if(hwnd) {
			nativeWindow = u64(reinterpret_cast<uintptr_t>(hwnd));
			HICON largeIcon = nullptr;
			HICON smallIcon = nullptr;
			ExtractIconExW(platform::getModuleFileName(nullptr), 0, &largeIcon, &smallIcon, 1);
			if(smallIcon) {
				SendMessage(hwnd, WM_SETICON, ICON_SMALL, LPARAM(smallIcon));
			}
			if(largeIcon) {
				SendMessage(hwnd, WM_SETICON, ICON_BIG, LPARAM(largeIcon));
			}
		}
	}
	#endif
	CrashHandler::setWindow(nativeWindow);
	
	setVSync(m_vsync);
	
	SDL_ShowWindow(m_window);
	SDL_HideCursor();
	
	setGamma(m_gamma);
	
	m_renderer->initialize();
	
	onCreate();
	onToggleFullscreen(m_fullscreen);
	updateSize(true);
	
	onShow(true);
	onFocus(true);
	
	return true;
}

void SDL3Window::setTitle(const std::string & title) {
	if(m_window) {
		SDL_SetWindowTitle(m_window, title.c_str());
	}
	m_title = title;
}

bool SDL3Window::setVSync(int vsync) {
	if(benchmark::isEnabled()) {
		vsync = 0;
	}
	if(m_gpuRenderer) {
		m_vsync = vsync;
		return m_gpuRenderer->setVSync(vsync);
	}
	if(m_window && !SDL_GL_SetSwapInterval(vsync)) {
		if(vsync != 0 && vsync != 1) {
			return setVSync(1);
		}
		return false;
	}
	m_vsync = vsync;
	return true;
}

bool SDL3Window::setGamma(float gamma) {
	// Hardware gamma ramp APIs were removed in SDL3; gamma will be handled in post-process shaders.
	m_gamma = gamma;
	if(m_gpuRenderer) {
		m_gpuRenderer->setGamma(gamma);
	}
	return true;
}

void SDL3Window::changeMode(DisplayMode mode, bool fullscreen) {
	
	if(!m_window) {
		m_mode = mode;
		m_fullscreen = fullscreen;
		return;
	}
	
	if(m_fullscreen == fullscreen && m_mode == mode) {
		return;
	}
	
	bool wasFullscreen = m_fullscreen;
	
	m_renderer->beforeResize(false);
	
	if(fullscreen) {
		if(mode.resolution == Vec2i(0)) {
			SDL_SetWindowFullscreenMode(m_window, nullptr);
		} else {
			SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
			SDL_DisplayMode closest;
			if(SDL_GetClosestFullscreenDisplayMode(display, mode.resolution.x, mode.resolution.y,
			                                       float(mode.refresh), true, &closest)) {
				SDL_SetWindowFullscreenMode(m_window, &closest);
			} else {
				SDL_SetWindowFullscreenMode(m_window, nullptr);
			}
		}
		if(!SDL_SetWindowFullscreen(m_window, true)) {
			LogWarning << "Failed to enter fullscreen: " << SDL_GetError();
			return;
		}
	} else {
		if(wasFullscreen) {
			if(!SDL_SetWindowFullscreen(m_window, false)) {
				LogWarning << "Failed to exit fullscreen: " << SDL_GetError();
				return;
			}
			SDL_RestoreWindow(m_window);
		}
		int targetW = std::max(1, int(std::lround(float(mode.resolution.x) / m_pixelScale.x)));
		int targetH = std::max(1, int(std::lround(float(mode.resolution.y) / m_pixelScale.y)));
		SDL_SetWindowSize(m_window, targetW, targetH);
	}
	
	if(wasFullscreen != fullscreen) {
		onToggleFullscreen(fullscreen);
	}
	
	if(fullscreen) {
		updateSize();
	}
	
	processEvents(false);
}

void SDL3Window::updateSize(bool force) {
	
	DisplayMode oldMode = m_mode;
	
	int lw = 0, lh = 0;
	int pw = 0, ph = 0;
	SDL_GetWindowSize(m_window, &lw, &lh);
	SDL_GetWindowSizeInPixels(m_window, &pw, &ph);
	
	if(lw > 0 && lh > 0 && pw > 0 && ph > 0) {
		m_pixelScale = Vec2f(float(pw) / float(lw), float(ph) / float(lh));
		m_mode.resolution = Vec2i(pw, ph);
	} else {
		m_pixelScale = Vec2f(1.f, 1.f);
		m_mode.resolution = Vec2i(std::max(1, lw), std::max(1, lh));
	}
	
	SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
	const SDL_DisplayMode * mode = SDL_GetCurrentDisplayMode(display);
	if(mode) {
		m_mode.refresh = int(std::lround(mode->refresh_rate));
	} else {
		m_mode.refresh = 0;
	}
	
	if(force || m_mode.resolution != oldMode.resolution) {
		m_renderer->afterResize();
		m_renderer->SetViewport(Rect(m_mode.resolution.x, m_mode.resolution.y));
	}
	
	if(force || m_mode != oldMode) {
		onResize(m_mode.resolution);
	}
	
}

void SDL3Window::setFullscreenMode(const DisplayMode & mode) {
	changeMode(mode, true);
}

void SDL3Window::setWindowSize(const Vec2i & size) {
	changeMode(size, false);
}

bool SDLCALL SDL3Window::eventFilter(void * userdata, SDL_Event * event) {
	
	ARX_UNUSED(userdata);
	
	if(s_mainWindow && event->type == SDL_EVENT_QUIT) {
		return s_mainWindow->onClose();
	}
	
	return true;
}

void SDL3Window::processEvents(bool waitForEvent) {
	
	SDL_Event event;
	bool hasEvent = waitForEvent ? SDL_WaitEvent(&event) : SDL_PollEvent(&event);
	while(hasEvent) {
		
		switch(event.type) {
			
			case SDL_EVENT_WINDOW_SHOWN:        onShow(true);  break;
			case SDL_EVENT_WINDOW_HIDDEN:       onShow(false); break;
			case SDL_EVENT_WINDOW_EXPOSED:      onPaint();     break;
			case SDL_EVENT_WINDOW_MINIMIZED:    onMinimize();  break;
			case SDL_EVENT_WINDOW_MAXIMIZED:    onMaximize();  break;
			case SDL_EVENT_WINDOW_RESTORED:     onRestore();   break;
			case SDL_EVENT_WINDOW_FOCUS_GAINED: onFocus(true); break;
			case SDL_EVENT_WINDOW_FOCUS_LOST:   onFocus(false); break;
			
			case SDL_EVENT_WINDOW_MOVED: {
				if(!m_fullscreen) {
					updateSize();
				}
				onMove(event.window.data1, event.window.data2);
				break;
			}
			
			case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			case SDL_EVENT_WINDOW_RESIZED:
			case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
			case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
			case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: {
				if(!(SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED)) {
					m_renderer->beforeResize(false);
					updateSize();
				}
				break;
			}
			
			case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
				break;
			}
			
			case SDL_EVENT_QUIT: {
				onDestroy();
				return;
			}
			
			case SDL_EVENT_DROP_FILE: {
				if(event.drop.data) {
					onDroppedFile(event.drop.data);
				}
				return;
			}
			
			default: break;
		}
		
		if(m_input) {
			m_input->onEvent(event);
		}
		
		hasEvent = SDL_PollEvent(&event);
	}
	
	if(!m_renderer->isInitialized()) {
		updateSize();
		m_renderer->afterResize();
		m_renderer->SetViewport(Rect(m_mode.resolution.x, m_mode.resolution.y));
	}
}

void SDL3Window::showFrame() {
	ARX_PROFILE_FUNC();
	if(m_gpuRenderer) {
		m_gpuRenderer->present();
	} else {
		SDL_GL_SwapWindow(m_window);
	}
}

void SDL3Window::hide() {
	SDL_HideWindow(m_window);
	onShow(false);
}

void SDL3Window::setMinimizeOnFocusLost(bool enabled) {
	if(m_minimizeOnFocusLost != AlwaysDisabled && m_minimizeOnFocusLost != AlwaysEnabled) {
		SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, enabled ? "1" : "0");
		m_minimizeOnFocusLost = enabled ? Enabled : Disabled;
	}
}

Window::MinimizeSetting SDL3Window::willMinimizeOnFocusLost() {
	return m_minimizeOnFocusLost;
}

std::string SDL3Window::getClipboardText() {
	char * text = SDL_GetClipboardText();
	std::string result;
	if(text) {
		result = text;
		SDL_free(text);
	}
	return result;
}

void SDL3Window::setClipboardText(const std::string & text) {
	SDL_SetClipboardText(text.c_str());
}

void SDL3Window::allowScreensaver(bool allowed) {
	
	if(m_allowScreensaver == AlwaysDisabled || m_allowScreensaver == AlwaysEnabled) {
		return;
	}
	
	MinimizeSetting setting = allowed ? Enabled : Disabled;
	if(m_allowScreensaver != setting) {
		if(allowed) {
			SDL_EnableScreenSaver();
		} else {
			SDL_DisableScreenSaver();
		}
		m_allowScreensaver = setting;
	}
}

InputBackend * SDL3Window::getInputBackend() {
	if(!m_input) {
		m_input = new SDL3InputBackend(this);
	}
	return m_input;
}
