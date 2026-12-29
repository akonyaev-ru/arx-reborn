/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn (fork of Arx Libertatis).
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

#include "graphics/sdlgpu/SDLGpuRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <unordered_set>

#include "core/Application.h"
#include "core/Config.h"
#include "game/Camera.h"
#include "graphics/sdlgpu/SDLGpuShaders.h"
#include "gui/Credits.h"
#include "io/log/Logger.h"
#include "io/resource/PakReader.h"
#include "platform/CrashHandler.h"
#include "platform/ProgramOptions.h"
#include "platform/profiler/Profiler.h"
#include "scene/Light.h"
#include "window/RenderWindow.h"

static bool g_disablePostProcess = false;
static bool g_logLoadedTextures = false;

static void disablePostProcessOption() {
	g_disablePostProcess = true;
}

static void logTexturesOption() {
	g_logLoadedTextures = true;
}

ARX_PROGRAM_OPTION("no-postprocess", "", "Disable HDR/ACES/Bloom/GTAO/PBR post-processing", &disablePostProcessOption)
ARX_PROGRAM_OPTION("log-textures", "", "Log 3D textures loaded by SDLGpuRenderer", &logTexturesOption)

namespace {

SDL_GPUBlendFactor mapBlendFactor(BlendingFactor factor) {
	switch(factor) {
		case BlendZero:             return SDL_GPU_BLENDFACTOR_ZERO;
		case BlendOne:              return SDL_GPU_BLENDFACTOR_ONE;
		case BlendSrcColor:         return SDL_GPU_BLENDFACTOR_SRC_COLOR;
		case BlendSrcAlpha:         return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
		case BlendInvSrcColor:      return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
		case BlendInvSrcAlpha:      return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
		case BlendSrcAlphaSaturate: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
		case BlendDstColor:         return SDL_GPU_BLENDFACTOR_DST_COLOR;
		case BlendDstAlpha:         return SDL_GPU_BLENDFACTOR_DST_ALPHA;
		case BlendInvDstColor:      return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
		case BlendInvDstAlpha:      return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
	}
	return SDL_GPU_BLENDFACTOR_ONE;
}

SDL_GPUSamplerAddressMode mapWrapMode(TextureStage::WrapMode mode) {
	switch(mode) {
		case TextureStage::WrapRepeat: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
		case TextureStage::WrapMirror: return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
		case TextureStage::WrapClamp:  return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	}
	return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
}

SDL_GPUFilter mapFilterMode(TextureStage::FilterMode mode) {
	switch(mode) {
		case TextureStage::FilterNearest: return SDL_GPU_FILTER_NEAREST;
		case TextureStage::FilterLinear:  return SDL_GPU_FILTER_LINEAR;
	}
	return SDL_GPU_FILTER_LINEAR;
}

u32 computeMipLevels(u32 width, u32 height) {
	u32 dim = std::max(width, height);
	u32 levels = 1;
	while(dim > 1) {
		dim >>= 1;
		levels++;
	}
	return levels;
}

float srgbChannelToLinear(float c) {
	float v = std::max(0.f, c);
	return (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

void convertImageToRgba8(const Image & src, std::vector<u8> & dst) {
	const size_t w = src.getWidth();
	const size_t h = src.getHeight();
	const size_t count = w * h;
	dst.resize(count * 4);
	const u8 * in = src.getData();
	u8 * out = dst.data();

	switch(src.getFormat()) {
		case Image::Format_R8G8B8A8:
			std::memcpy(out, in, count * 4);
			break;
		case Image::Format_B8G8R8A8:
			for(size_t i = 0; i < count; i++) {
				out[i * 4 + 0] = in[i * 4 + 2];
				out[i * 4 + 1] = in[i * 4 + 1];
				out[i * 4 + 2] = in[i * 4 + 0];
				out[i * 4 + 3] = in[i * 4 + 3];
			}
			break;
		case Image::Format_R8G8B8:
			for(size_t i = 0; i < count; i++) {
				out[i * 4 + 0] = in[i * 3 + 0];
				out[i * 4 + 1] = in[i * 3 + 1];
				out[i * 4 + 2] = in[i * 3 + 2];
				out[i * 4 + 3] = 255;
			}
			break;
		case Image::Format_B8G8R8:
			for(size_t i = 0; i < count; i++) {
				out[i * 4 + 0] = in[i * 3 + 2];
				out[i * 4 + 1] = in[i * 3 + 1];
				out[i * 4 + 2] = in[i * 3 + 0];
				out[i * 4 + 3] = 255;
			}
			break;
		case Image::Format_L8A8:
			for(size_t i = 0; i < count; i++) {
				u8 lum = in[i * 2 + 0];
				out[i * 4 + 0] = lum;
				out[i * 4 + 1] = lum;
				out[i * 4 + 2] = lum;
				out[i * 4 + 3] = in[i * 2 + 1];
			}
			break;
		case Image::Format_L8:
			for(size_t i = 0; i < count; i++) {
				u8 lum = in[i];
				out[i * 4 + 0] = lum;
				out[i * 4 + 1] = lum;
				out[i * 4 + 2] = lum;
				out[i * 4 + 3] = 255;
			}
			break;
		case Image::Format_A8:
			for(size_t i = 0; i < count; i++) {
				out[i * 4 + 0] = 255;
				out[i * 4 + 1] = 255;
				out[i * 4 + 2] = 255;
				out[i * 4 + 3] = in[i];
			}
			break;
		default:
			std::fill(dst.begin(), dst.end(), u8(255));
			break;
	}
}

template <typename Vertex>
SDLGpuRenderer::VertexLayout layoutForVertex();

template <>
SDLGpuRenderer::VertexLayout layoutForVertex<TexturedVertex>() {
	return SDLGpuRenderer::LayoutTL;
}

template <>
SDLGpuRenderer::VertexLayout layoutForVertex<SMY_VERTEX>() {
	return SDLGpuRenderer::LayoutSMY;
}

template <>
SDLGpuRenderer::VertexLayout layoutForVertex<SMY_VERTEX3>() {
	return SDLGpuRenderer::LayoutSMY3;
}

template <class Vertex>
class SDLGpuVertexBuffer final : public VertexBuffer<Vertex> {
	
	using Base = VertexBuffer<Vertex>;
	
public:
	
	SDLGpuVertexBuffer(SDLGpuRenderer * renderer, size_t capacity)
		: Base(capacity)
		, m_renderer(renderer)
		, m_vertices(capacity)
	{ }
	
	void setData(const Vertex * vertices, size_t count, size_t offset = 0, BufferFlags flags = 0) override {
		ARX_UNUSED(flags);
		arx_assert(offset + count <= m_vertices.size());
		if(count > 0) {
			std::memcpy(m_vertices.data() + offset, vertices, count * sizeof(Vertex));
		}
	}
	
	Vertex * lock(BufferFlags flags = 0, size_t offset = 0, size_t count = size_t(-1)) override {
		ARX_UNUSED(flags);
		ARX_UNUSED(count);
		arx_assert(offset <= m_vertices.size());
		return m_vertices.data() + offset;
	}
	
	void unlock() override { }
	
	void draw(Renderer::Primitive primitive, size_t count, size_t offset = 0) const override {
		if(count == 0) {
			return;
		}
		arx_assert(offset + count <= m_vertices.size());
		m_renderer->recordDraw(layoutForVertex<Vertex>(), primitive,
		                       m_vertices.data() + offset, sizeof(Vertex), count,
		                       nullptr, 0);
	}
	
	void drawIndexed(Renderer::Primitive primitive, size_t count, size_t offset,
	                 const unsigned short * indices, size_t nbindices) const override {
		if(count == 0 || nbindices == 0) {
			return;
		}
		arx_assert(offset + count <= m_vertices.size());
		m_renderer->recordDraw(layoutForVertex<Vertex>(), primitive,
		                       m_vertices.data() + offset, sizeof(Vertex), count,
		                       indices, nbindices);
	}
	
private:
	
	SDLGpuRenderer * m_renderer;
	std::vector<Vertex> m_vertices;
	
};

} // namespace

// ============================================================================
// SDLGpuTexture
// ============================================================================

SDLGpuTexture::SDLGpuTexture(SDLGpuRenderer * renderer)
	: m_renderer(renderer)
	, m_handle(nullptr)
	, m_normalHandle(nullptr)
	, m_ormHandle(nullptr)
	, m_surfaceKind(SurfaceStandard)
	, m_mipLevels(1)
	, m_normalMipLevels(1)
	, m_ormMipLevels(1)
	, m_normalSize(0)
	, m_ormSize(0)
	, m_isHardwareSrgb(false)
	, m_pendingUpload(false)
{ }

SDLGpuTexture::~SDLGpuTexture() {
	destroy();
	m_renderer->onTextureDestroyed(this);
}

bool SDLGpuTexture::create() {
	destroy();
	
	if(m_size.x <= 0 || m_size.y <= 0 || !m_renderer->getDevice()) {
		return false;
	}
	
	m_storedSize = m_size;
	u32 w = u32(m_storedSize.x);
	u32 h = u32(m_storedSize.y);
	m_mipLevels = hasMipmaps() ? computeMipLevels(w, h) : 1u;
	m_isHardwareSrgb = hasMipmaps() && !isIntensity() && m_renderer->supportsSrgbAlbedo();
	
	SDL_GPUTextureCreateInfo info = { };
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = m_isHardwareSrgb
	              ? SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB
	              : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	if(m_mipLevels > 1) {
		info.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
	}
	info.width = w;
	info.height = h;
	info.layer_count_or_depth = 1;
	info.num_levels = m_mipLevels;
	info.sample_count = SDL_GPU_SAMPLECOUNT_1;
	
	m_handle = SDL_CreateGPUTexture(m_renderer->getDevice(), &info);
	if(!m_handle) {
		LogError << "SDL_CreateGPUTexture(" << w << "x" << h << ") failed: " << SDL_GetError();
		return false;
	}
	
	return true;
}

void SDLGpuTexture::classifySurfaceKind() {
	m_surfaceKind = SurfaceStandard;
	if(m_filename.empty() || !hasMipmaps()) {
		return;
	}
	std::string name = m_filename.string();
	std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
		return char(std::tolower(c));
	});
	auto has = [&](const char * needle) {
		return name.find(needle) != std::string::npos;
	};
	if(has("interface/") || has("icon") || has("item_bottle") || has("spider")) {
		return;
	}
	if((has("(water)") || has("[water]") || has("_water") || has("cavewater") || has("gobwater"))
	   && !has("drop") && !has("mud")) {
		m_surfaceKind = SurfaceWater;
	} else if((has("[lava]") || has("(lava)") || has("lava")) && !has("stained_glass")) {
		m_surfaceKind = SurfaceLava;
	} else if(has("[metal]") || has("[iron]") || has("[weapon]") || has("_metal")) {
		m_surfaceKind = SurfaceMetal;
	} else if(has("[ice]") || has("wet stone") || has("wet_stone")) {
		m_surfaceKind = SurfaceWetOrIce;
	}
}

void SDLGpuTexture::loadPbrSidecarMaps() {
	if(m_filename.empty() || !hasMipmaps() || !g_resources || !m_renderer || !m_renderer->getDevice()) {
		return;
	}
	if(g_logLoadedTextures) {
		LogInfo << "3D Texture: " << m_filename.string() << " (" << m_size.x << "x" << m_size.y << ")";
	}
	
	std::string stem = m_filename.string();
	size_t dot = stem.find_last_of('.');
	if(dot != std::string::npos) {
		stem.resize(dot);
	}
	
	auto loadSidecar = [&](const char * suffix, SDL_GPUTexture * & outHandle, u32 & outMips,
	                       Vec2i & outSize, std::vector<u8> & outStaging) {
		res::path sidecarPath(stem + suffix);
		if(!g_resources->getFile(sidecarPath)) {
			return;
		}
		Image img;
		if(!img.load(sidecarPath) || !img.isValid()) {
			return;
		}
		u32 sw = u32(img.getWidth());
		u32 sh = u32(img.getHeight());
		if(sw == 0 || sh == 0) {
			return;
		}
		u32 mips = computeMipLevels(sw, sh);
		SDL_GPUTextureCreateInfo info = { };
		info.type = SDL_GPU_TEXTURETYPE_2D;
		info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
		info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
		if(mips > 1) {
			info.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
		}
		info.width = sw;
		info.height = sh;
		info.layer_count_or_depth = 1;
		info.num_levels = mips;
		info.sample_count = SDL_GPU_SAMPLECOUNT_1;
		
		SDL_GPUTexture * tex = SDL_CreateGPUTexture(m_renderer->getDevice(), &info);
		if(!tex) {
			return;
		}
		convertImageToRgba8(img, outStaging);
		outHandle = tex;
		outMips = mips;
		outSize = Vec2i(int(sw), int(sh));
		LogDebug("Loaded PBR sidecar: " << sidecarPath.string() << " (" << sw << "x" << sh << ")");
	};
	
	if(!m_normalHandle) {
		loadSidecar("_normal.png", m_normalHandle, m_normalMipLevels, m_normalSize, m_normalStagingRgba);
	}
	if(!m_ormHandle) {
		loadSidecar("_orm.png", m_ormHandle, m_ormMipLevels, m_ormSize, m_ormStagingRgba);
	}
}

void SDLGpuTexture::upload() {
	if(!m_handle) {
		if(!create()) {
			return;
		}
	}
	if(!m_image.isValid()) {
		return;
	}
	convertImageToRgba8(m_image, m_stagingRgba);
	classifySurfaceKind();
	loadPbrSidecarMaps();
	if(!m_pendingUpload) {
		m_pendingUpload = true;
		m_renderer->queueTextureUpload(this);
	}
}

void SDLGpuTexture::destroy() {
	m_pendingUpload = false;
	releaseStagingRgba();
	if(m_renderer && m_renderer->getDevice()) {
		if(m_handle) {
			SDL_ReleaseGPUTexture(m_renderer->getDevice(), m_handle);
			m_handle = nullptr;
		}
		if(m_normalHandle) {
			SDL_ReleaseGPUTexture(m_renderer->getDevice(), m_normalHandle);
			m_normalHandle = nullptr;
		}
		if(m_ormHandle) {
			SDL_ReleaseGPUTexture(m_renderer->getDevice(), m_ormHandle);
			m_ormHandle = nullptr;
		}
	}
	m_normalSize = Vec2i(0);
	m_ormSize = Vec2i(0);
}

// ============================================================================
// SDLGpuTextureStage
// ============================================================================

SDLGpuTextureStage::SDLGpuTextureStage(unsigned int stage)
	: TextureStage(stage)
	, m_tex(nullptr)
	, m_colorOp(stage == 0 ? OpModulate : OpDisable)
	, m_alphaOp(stage == 0 ? OpSelectArg1 : OpDisable)
	, m_lodBias(0.f)
{ }

void SDLGpuTextureStage::setTexture(Texture * pTexture) {
	m_tex = static_cast<SDLGpuTexture *>(pTexture);
}

void SDLGpuTextureStage::resetTexture() {
	m_tex = nullptr;
}

// ============================================================================
// SDLGpuRenderer
// ============================================================================

SDLGpuRenderer::SDLGpuRenderer(SDL_Window * window)
	: m_window(window)
	, m_device(nullptr)
	, m_windowClaimed(false)
	, m_presentMode(SDL_GPU_PRESENTMODE_VSYNC)
	, m_colorFormat(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM)
	, m_hdrFormat(SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT)
	, m_depthFormat(SDL_GPU_TEXTUREFORMAT_D32_FLOAT)
	, m_depthSampleable(false)
	, m_srgbAlbedoSupported(false)
	, m_hdrSupported(false)
	, m_requestedPostProcess(true)
	, m_postProcessEnabled(true)
	, m_vsTL(nullptr)
	, m_vsSMY(nullptr)
	, m_vsSMY3(nullptr)
	, m_fsLegacy(nullptr)
	, m_vsFullscreen(nullptr)
	, m_fsGtao(nullptr)
	, m_fsAoBlur(nullptr)
	, m_fsBloomPrefilter(nullptr)
	, m_fsBloomBlur(nullptr)
	, m_fsTonemap(nullptr)
	, m_vsShadowSMY(nullptr)
	, m_vsShadowTL(nullptr)
	, m_fsShadowDepth(nullptr)
	, m_fsVolumetric(nullptr)
	, m_fsVolBlur(nullptr)
	, m_pipeGtao(nullptr)
	, m_pipeAoBlur(nullptr)
	, m_pipeBloomPrefilter(nullptr)
	, m_pipeBloomBlur(nullptr)
	, m_pipeTonemap(nullptr)
	, m_pipeShadowSMY(nullptr)
	, m_pipeShadowSMY3(nullptr)
	, m_pipeShadowTL(nullptr)
	, m_pipeVolumetric(nullptr)
	, m_pipeVolBlur(nullptr)
	, m_postLinearSampler(nullptr)
	, m_postNearestSampler(nullptr)
	, m_hdrTarget(nullptr)
	, m_colorTarget(nullptr)
	, m_depthTarget(nullptr)
	, m_shadowAtlas(nullptr)
	, m_aoTarget(nullptr)
	, m_aoBlurTemp(nullptr)
	, m_volTarget(nullptr)
	, m_volBlurTemp(nullptr)
	, m_volUpscaled(nullptr)
	, m_bloomNearA(nullptr)
	, m_bloomNearB(nullptr)
	, m_bloomWideA(nullptr)
	, m_bloomWideB(nullptr)
	, m_targetWidth(0)
	, m_targetHeight(0)
	, m_halfWidth(0)
	, m_halfHeight(0)
	, m_quarterWidth(0)
	, m_quarterHeight(0)
	, m_dummyWhiteTex(nullptr)
	, m_dummyFlatNormalTex(nullptr)
	, m_dummyDefaultOrmTex(nullptr)
	, m_lightUniforms{}
	, m_prevShadowPositions{ Vec3f(0.f), Vec3f(0.f), Vec3f(0.f), Vec3f(0.f) }
	, m_prevShadowCount(0)
	, m_vertexGpuBuf(nullptr)
	, m_vertexTransferBuf(nullptr)
	, m_vertexBufCapacity(0)
	, m_indexGpuBuf(nullptr)
	, m_indexTransferBuf(nullptr)
	, m_indexBufCapacity(0)
	, m_texUploadTransferBuf(nullptr)
	, m_texUploadTransferCapacity(0)
	, m_view(1.f)
	, m_projection(1.f)
	, m_sceneView(1.f)
	, m_sceneProjection(1.f)
	, m_viewport(0, 0)
	, m_scissor(0, 0)
	, m_fogColor(Color::black)
	, m_fogStart(0.f)
	, m_fogEnd(1.f)
	, m_fillMode(FillSolid)
	, m_maxAnisotropy(1.f)
	, m_maxSupportedAnisotropy(16.f)
	, m_gamma(1.f)
	, m_sceneCameraPos(0.f)
	, m_in3DScene(false)
	, m_sceneHadFog(false)
	, m_hasRenderedOffscreen(false)
{ }

SDLGpuRenderer::~SDLGpuRenderer() {
	if(isInitialized()) {
		shutdown();
	}
	
	ReleaseAllTextures();
	
	if(m_device) {
		for(auto & [key, pipe] : m_pipelines) {
			SDL_ReleaseGPUGraphicsPipeline(m_device, pipe);
		}
		m_pipelines.clear();
		
		if(m_pipeGtao) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeGtao);
		if(m_pipeAoBlur) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeAoBlur);
		if(m_pipeBloomPrefilter) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeBloomPrefilter);
		if(m_pipeBloomBlur) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeBloomBlur);
		if(m_pipeTonemap) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeTonemap);
		if(m_pipeShadowSMY) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowSMY);
		if(m_pipeShadowSMY3) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowSMY3);
		if(m_pipeShadowTL) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowTL);
		if(m_pipeVolumetric) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeVolumetric);
		if(m_pipeVolBlur) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeVolBlur);
		
		for(auto & [key, sampler] : m_samplers) {
			SDL_ReleaseGPUSampler(m_device, sampler);
		}
		m_samplers.clear();
		
		if(m_postLinearSampler) SDL_ReleaseGPUSampler(m_device, m_postLinearSampler);
		if(m_postNearestSampler) SDL_ReleaseGPUSampler(m_device, m_postNearestSampler);
		
		releaseRenderTargets();
		
		if(m_dummyWhiteTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyWhiteTex);
			m_dummyWhiteTex = nullptr;
		}
		if(m_dummyFlatNormalTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyFlatNormalTex);
			m_dummyFlatNormalTex = nullptr;
		}
		if(m_dummyDefaultOrmTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyDefaultOrmTex);
			m_dummyDefaultOrmTex = nullptr;
		}
		if(m_vertexGpuBuf) {
			SDL_ReleaseGPUBuffer(m_device, m_vertexGpuBuf);
		}
		if(m_vertexTransferBuf) {
			SDL_ReleaseGPUTransferBuffer(m_device, m_vertexTransferBuf);
		}
		if(m_indexGpuBuf) {
			SDL_ReleaseGPUBuffer(m_device, m_indexGpuBuf);
		}
		if(m_indexTransferBuf) {
			SDL_ReleaseGPUTransferBuffer(m_device, m_indexTransferBuf);
		}
		if(m_texUploadTransferBuf) {
			SDL_ReleaseGPUTransferBuffer(m_device, m_texUploadTransferBuf);
		}
		if(m_vsTL) SDL_ReleaseGPUShader(m_device, m_vsTL);
		if(m_vsSMY) SDL_ReleaseGPUShader(m_device, m_vsSMY);
		if(m_vsSMY3) SDL_ReleaseGPUShader(m_device, m_vsSMY3);
		if(m_fsLegacy) SDL_ReleaseGPUShader(m_device, m_fsLegacy);
		if(m_vsFullscreen) SDL_ReleaseGPUShader(m_device, m_vsFullscreen);
		if(m_fsGtao) SDL_ReleaseGPUShader(m_device, m_fsGtao);
		if(m_fsAoBlur) SDL_ReleaseGPUShader(m_device, m_fsAoBlur);
		if(m_fsBloomPrefilter) SDL_ReleaseGPUShader(m_device, m_fsBloomPrefilter);
		if(m_fsBloomBlur) SDL_ReleaseGPUShader(m_device, m_fsBloomBlur);
		if(m_fsTonemap) SDL_ReleaseGPUShader(m_device, m_fsTonemap);
		if(m_vsShadowSMY) SDL_ReleaseGPUShader(m_device, m_vsShadowSMY);
		if(m_vsShadowTL) SDL_ReleaseGPUShader(m_device, m_vsShadowTL);
		if(m_fsShadowDepth) SDL_ReleaseGPUShader(m_device, m_fsShadowDepth);
		if(m_fsVolumetric) SDL_ReleaseGPUShader(m_device, m_fsVolumetric);
		if(m_fsVolBlur) SDL_ReleaseGPUShader(m_device, m_fsVolBlur);
		
		if(m_windowClaimed && m_window) {
			SDL_ReleaseWindowFromGPUDevice(m_device, m_window);
			m_windowClaimed = false;
		}
		SDL_DestroyGPUDevice(m_device);
		m_device = nullptr;
	}
}

bool SDLGpuRenderer::createDevice(SDL_Window * window, bool debugMode) {
	m_window = window;
	const SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_SPIRV;
	m_device = SDL_CreateGPUDevice(formats, debugMode, nullptr);
	if(!m_device) {
		LogError << "SDL_CreateGPUDevice failed: " << SDL_GetError();
		return false;
	}
	if(!SDL_ClaimWindowForGPUDevice(m_device, m_window)) {
		LogError << "SDL_ClaimWindowForGPUDevice failed: " << SDL_GetError();
		SDL_DestroyGPUDevice(m_device);
		m_device = nullptr;
		return false;
	}
	m_windowClaimed = true;
	
	const char * driver = SDL_GetGPUDeviceDriver(m_device);
	if(!driver) {
		driver = "(unknown)";
	}
	
	const SDL_GPUTextureUsageFlags depthSampleUsage =
		SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	if(SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
	                                SDL_GPU_TEXTURETYPE_2D, depthSampleUsage)) {
		m_depthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
		m_depthSampleable = true;
	} else if(SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
	                                       SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
		m_depthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
		m_depthSampleable = false;
	} else {
		m_depthFormat = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
		m_depthSampleable = SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D24_UNORM,
		                                                 SDL_GPU_TEXTURETYPE_2D, depthSampleUsage);
	}
	
	const SDL_GPUTextureUsageFlags hdrUsage =
		SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	m_hdrSupported = SDL_GPUTextureSupportsFormat(m_device, m_hdrFormat, SDL_GPU_TEXTURETYPE_2D, hdrUsage);
	m_requestedPostProcess = config.video.remasterGraphics;
	m_postProcessEnabled = m_hdrSupported && m_requestedPostProcess && !g_disablePostProcess;
	
	const SDL_GPUTextureUsageFlags srgbMipUsage =
		SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
	m_srgbAlbedoSupported = SDL_GPUTextureSupportsFormat(m_device,
	                                                     SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB,
	                                                     SDL_GPU_TEXTURETYPE_2D, srgbMipUsage);
	
	LogInfo << "Using SDL_GPU backend: " << driver
	        << " (HDR/ACES/Bloom:" << (m_postProcessEnabled ? "on" : "off")
	        << ", sRGB-Mip:" << (m_srgbAlbedoSupported ? "on" : "off")
	        << ", GTAO:" << ((m_postProcessEnabled && m_depthSampleable) ? "on" : "off") << ")";
	CrashHandler::setVariable("GPU backend", std::string("SDL_GPU (") + driver + ")");
	credits::setLibraryCredits("graphics", std::string("SDL_GPU (") + driver + ")");
	
	return true;
}

const char * SDLGpuRenderer::getBackendDriverName() const {
	if(!m_device) {
		return "(none)";
	}
	const char * driver = SDL_GetGPUDeviceDriver(m_device);
	return driver ? driver : "(unknown)";
}

void SDLGpuRenderer::createShaders() {
	SDL_GPUShaderFormat supported = SDL_GetGPUShaderFormats(m_device);
	const bool useMSL = (supported & SDL_GPU_SHADERFORMAT_MSL) != 0;
	
	auto loadShader = [&](const unsigned char * spv, size_t spvSize,
	                      const unsigned char * msl, size_t mslSize,
	                      SDL_GPUShaderStage stage, Uint32 numSamplers, Uint32 numUniforms) -> SDL_GPUShader * {
		SDL_GPUShaderCreateInfo info = { };
		info.stage = stage;
		info.num_samplers = numSamplers;
		info.num_storage_textures = 0;
		info.num_storage_buffers = 0;
		info.num_uniform_buffers = numUniforms;
		if(useMSL) {
			info.format = SDL_GPU_SHADERFORMAT_MSL;
			info.code = msl;
			info.code_size = mslSize;
			info.entrypoint = "main0";
		} else {
			info.format = SDL_GPU_SHADERFORMAT_SPIRV;
			info.code = spv;
			info.code_size = spvSize;
			info.entrypoint = "main";
		}
		SDL_GPUShader * shader = SDL_CreateGPUShader(m_device, &info);
		if(!shader) {
			LogCritical << "SDL_CreateGPUShader failed: " << SDL_GetError();
		}
		return shader;
	};
	
	using namespace arx::sdlgpu::shaders;
	m_vsTL = loadShader(arx_tl_vert_spirv, sizeof(arx_tl_vert_spirv),
	                    arx_tl_vert_msl, sizeof(arx_tl_vert_msl) - 1,
	                    SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_vsSMY = loadShader(arx_smy_vert_spirv, sizeof(arx_smy_vert_spirv),
	                     arx_smy_vert_msl, sizeof(arx_smy_vert_msl) - 1,
	                     SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_vsSMY3 = loadShader(arx_smy3_vert_spirv, sizeof(arx_smy3_vert_spirv),
	                      arx_smy3_vert_msl, sizeof(arx_smy3_vert_msl) - 1,
	                      SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_fsLegacy = loadShader(arx_legacy_frag_spirv, sizeof(arx_legacy_frag_spirv),
	                        arx_legacy_frag_msl, sizeof(arx_legacy_frag_msl) - 1,
	                        SDL_GPU_SHADERSTAGE_FRAGMENT, 6, 2);
	
	m_vsFullscreen = loadShader(arx_fullscreen_vert_spirv, sizeof(arx_fullscreen_vert_spirv),
	                            arx_fullscreen_vert_msl, sizeof(arx_fullscreen_vert_msl) - 1,
	                            SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
	m_fsGtao = loadShader(arx_gtao_frag_spirv, sizeof(arx_gtao_frag_spirv),
	                      arx_gtao_frag_msl, sizeof(arx_gtao_frag_msl) - 1,
	                      SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
	m_fsAoBlur = loadShader(arx_ao_blur_frag_spirv, sizeof(arx_ao_blur_frag_spirv),
	                        arx_ao_blur_frag_msl, sizeof(arx_ao_blur_frag_msl) - 1,
	                        SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
	m_fsBloomPrefilter = loadShader(arx_bloom_prefilter_frag_spirv, sizeof(arx_bloom_prefilter_frag_spirv),
	                                arx_bloom_prefilter_frag_msl, sizeof(arx_bloom_prefilter_frag_msl) - 1,
	                                SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
	m_fsBloomBlur = loadShader(arx_bloom_blur_frag_spirv, sizeof(arx_bloom_blur_frag_spirv),
	                           arx_bloom_blur_frag_msl, sizeof(arx_bloom_blur_frag_msl) - 1,
	                           SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
	m_fsTonemap = loadShader(arx_tonemap_frag_spirv, sizeof(arx_tonemap_frag_spirv),
	                         arx_tonemap_frag_msl, sizeof(arx_tonemap_frag_msl) - 1,
	                         SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1);
	m_vsShadowSMY = loadShader(arx_shadow_smy_vert_spirv, sizeof(arx_shadow_smy_vert_spirv),
	                           arx_shadow_smy_vert_msl, sizeof(arx_shadow_smy_vert_msl) - 1,
	                           SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_vsShadowTL = loadShader(arx_shadow_tl_vert_spirv, sizeof(arx_shadow_tl_vert_spirv),
	                          arx_shadow_tl_vert_msl, sizeof(arx_shadow_tl_vert_msl) - 1,
	                          SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_fsShadowDepth = loadShader(arx_shadow_depth_frag_spirv, sizeof(arx_shadow_depth_frag_spirv),
	                             arx_shadow_depth_frag_msl, sizeof(arx_shadow_depth_frag_msl) - 1,
	                             SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
	m_fsVolumetric = loadShader(arx_volumetric_frag_spirv, sizeof(arx_volumetric_frag_spirv),
	                            arx_volumetric_frag_msl, sizeof(arx_volumetric_frag_msl) - 1,
	                            SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
	m_fsVolBlur = loadShader(arx_vol_blur_frag_spirv, sizeof(arx_vol_blur_frag_spirv),
	                         arx_vol_blur_frag_msl, sizeof(arx_vol_blur_frag_msl) - 1,
	                         SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
}

void SDLGpuRenderer::createPostProcessPipelines() {
	auto makePostPipe = [&](SDL_GPUShader * fs, SDL_GPUTextureFormat targetFormat) -> SDL_GPUGraphicsPipeline * {
		if(!m_vsFullscreen || !fs) {
			return nullptr;
		}
		SDL_GPUColorTargetDescription colorDesc = { };
		colorDesc.format = targetFormat;
		colorDesc.blend_state.enable_blend = false;
		
		SDL_GPUGraphicsPipelineCreateInfo info = { };
		info.vertex_shader = m_vsFullscreen;
		info.fragment_shader = fs;
		info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
		info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
		info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
		info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
		info.depth_stencil_state.enable_depth_test = false;
		info.depth_stencil_state.enable_depth_write = false;
		info.target_info.color_target_descriptions = &colorDesc;
		info.target_info.num_color_targets = 1;
		info.target_info.has_depth_stencil_target = false;
		
		SDL_GPUGraphicsPipeline * pipe = SDL_CreateGPUGraphicsPipeline(m_device, &info);
		if(!pipe) {
			LogError << "Failed to create post-process pipeline: " << SDL_GetError();
		}
		return pipe;
	};
	
	m_pipeGtao = makePostPipe(m_fsGtao, SDL_GPU_TEXTUREFORMAT_R8_UNORM);
	m_pipeAoBlur = makePostPipe(m_fsAoBlur, SDL_GPU_TEXTUREFORMAT_R8_UNORM);
	m_pipeBloomPrefilter = makePostPipe(m_fsBloomPrefilter, m_hdrFormat);
	m_pipeBloomBlur = makePostPipe(m_fsBloomBlur, m_hdrFormat);
	m_pipeTonemap = makePostPipe(m_fsTonemap, m_colorFormat);
	m_pipeVolumetric = makePostPipe(m_fsVolumetric, m_hdrFormat);
	m_pipeVolBlur = makePostPipe(m_fsVolBlur, m_hdrFormat);
	
	auto makeShadowPipe = [&](SDL_GPUShader * vs, Uint32 pitch, SDL_GPUVertexElementFormat posFmt,
	                          Uint32 posOffset, Uint32 uvOffset) -> SDL_GPUGraphicsPipeline * {
		if(!vs || !m_fsShadowDepth) {
			return nullptr;
		}
		SDL_GPUVertexBufferDescription vbDesc = { };
		vbDesc.slot = 0;
		vbDesc.pitch = pitch;
		vbDesc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
		vbDesc.instance_step_rate = 0;
		
		SDL_GPUVertexAttribute attrs[2] = {
			{ 0, 0, posFmt, posOffset },
			{ 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, uvOffset }
		};
		
		SDL_GPUGraphicsPipelineCreateInfo info = { };
		info.vertex_shader = vs;
		info.fragment_shader = m_fsShadowDepth;
		info.vertex_input_state.vertex_buffer_descriptions = &vbDesc;
		info.vertex_input_state.num_vertex_buffers = 1;
		info.vertex_input_state.vertex_attributes = attrs;
		info.vertex_input_state.num_vertex_attributes = 2;
		info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
		info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
		info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
		info.rasterizer_state.enable_depth_bias = true;
		info.rasterizer_state.depth_bias_constant_factor = 1.5f;
		info.rasterizer_state.depth_bias_slope_factor = 2.0f;
		info.rasterizer_state.depth_bias_clamp = 0.f;
		info.rasterizer_state.enable_depth_clip = true;
		info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
		info.depth_stencil_state.enable_depth_test = true;
		info.depth_stencil_state.enable_depth_write = true;
		info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
		info.depth_stencil_state.enable_stencil_test = false;
		info.target_info.num_color_targets = 0;
		info.target_info.has_depth_stencil_target = true;
		info.target_info.depth_stencil_format = m_depthFormat;
		
		SDL_GPUGraphicsPipeline * pipe = SDL_CreateGPUGraphicsPipeline(m_device, &info);
		if(!pipe) {
			LogError << "Failed to create shadow pipeline: " << SDL_GetError();
		}
		return pipe;
	};
	
	m_pipeShadowSMY = makeShadowPipe(m_vsShadowSMY, Uint32(sizeof(SMY_VERTEX)),
	                                 SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
	                                 Uint32(offsetof(SMY_VERTEX, p)), Uint32(offsetof(SMY_VERTEX, uv)));
	m_pipeShadowSMY3 = makeShadowPipe(m_vsShadowSMY, Uint32(sizeof(SMY_VERTEX3)),
	                                  SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
	                                  Uint32(offsetof(SMY_VERTEX3, p)), Uint32(offsetof(SMY_VERTEX3, uv)));
	m_pipeShadowTL = makeShadowPipe(m_vsShadowTL, Uint32(sizeof(TexturedVertex)),
	                                SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
	                                Uint32(offsetof(TexturedVertex, p)), Uint32(offsetof(TexturedVertex, uv)));
	
	SDL_GPUSamplerCreateInfo linInfo = { };
	linInfo.min_filter = SDL_GPU_FILTER_LINEAR;
	linInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
	linInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
	linInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	linInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	linInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	m_postLinearSampler = SDL_CreateGPUSampler(m_device, &linInfo);
	
	SDL_GPUSamplerCreateInfo nearInfo = linInfo;
	nearInfo.min_filter = SDL_GPU_FILTER_NEAREST;
	nearInfo.mag_filter = SDL_GPU_FILTER_NEAREST;
	m_postNearestSampler = SDL_CreateGPUSampler(m_device, &nearInfo);
}

void SDLGpuRenderer::createDummyTexture() {
	SDL_GPUTextureCreateInfo texInfo = { };
	texInfo.type = SDL_GPU_TEXTURETYPE_2D;
	texInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	texInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	texInfo.width = 1;
	texInfo.height = 1;
	texInfo.layer_count_or_depth = 1;
	texInfo.num_levels = 1;
	texInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
	m_dummyWhiteTex = SDL_CreateGPUTexture(m_device, &texInfo);
	m_dummyFlatNormalTex = SDL_CreateGPUTexture(m_device, &texInfo);
	m_dummyDefaultOrmTex = SDL_CreateGPUTexture(m_device, &texInfo);
	
	SDL_GPUTransferBufferCreateInfo tbInfo = { };
	tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tbInfo.size = 48;
	SDL_GPUTransferBuffer * tb = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
	u8 * ptr = static_cast<u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, false));
	if(ptr) {
		const u8 white[4] = { 255, 255, 255, 255 };
		const u8 flatNormal[4] = { 128, 128, 255, 255 };
		const u8 defaultOrm[4] = { 255, 190, 0, 255 };
		std::memcpy(ptr + 0, white, 4);
		std::memcpy(ptr + 16, flatNormal, 4);
		std::memcpy(ptr + 32, defaultOrm, 4);
		SDL_UnmapGPUTransferBuffer(m_device, tb);
	}
	
	SDL_GPUCommandBuffer * cmd = SDL_AcquireGPUCommandBuffer(m_device);
	SDL_GPUCopyPass * copy = SDL_BeginGPUCopyPass(cmd);
	auto upload1x1 = [&](SDL_GPUTexture * dstTex, u32 offset) {
		SDL_GPUTextureTransferInfo src = { };
		src.transfer_buffer = tb;
		src.offset = offset;
		SDL_GPUTextureRegion dst = { };
		dst.texture = dstTex;
		dst.w = 1;
		dst.h = 1;
		dst.d = 1;
		SDL_UploadToGPUTexture(copy, &src, &dst, false);
	};
	upload1x1(m_dummyWhiteTex, 0);
	upload1x1(m_dummyFlatNormalTex, 16);
	upload1x1(m_dummyDefaultOrmTex, 32);
	SDL_EndGPUCopyPass(copy);
	SDL_SubmitGPUCommandBuffer(cmd);
	SDL_ReleaseGPUTransferBuffer(m_device, tb);
}

void SDLGpuRenderer::prewarmPipelines() {
	const RenderState commonStates[] = {
		render3D(),
		render3D().cull(),
		render3D().alphaCutout(),
		render3D().cull().alphaCutout(),
		render3D().blend(),
		render3D().blendAdditive(),
		render3D().depthWrite(false).blend(),
		render3D().depthWrite(false).blendAdditive(),
		render3D().depthWrite(false).blend(BlendZero, BlendSrcColor),
		render3D().depthWrite(false).blend(BlendDstColor, BlendSrcColor),
		render3D().depthOffset(1).depthWrite(false).blend(),
		render3D().depthOffset(2).depthWrite(false).blend(BlendZero, BlendSrcColor),
		render2D(),
		RenderState(),
		RenderState().blendAdditive(),
	};
	for(const RenderState & st : commonStates) {
		getOrCreatePipeline(LayoutTL, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST, FillSolid, st, false);
		if(m_hdrSupported) {
			getOrCreatePipeline(LayoutTL, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST, FillSolid, st, true);
			getOrCreatePipeline(LayoutSMY, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST, FillSolid, st, true);
			getOrCreatePipeline(LayoutSMY3, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST, FillSolid, st, true);
		}
		getOrCreatePipeline(LayoutSMY, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST, FillSolid, st, false);
		getOrCreatePipeline(LayoutSMY3, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST, FillSolid, st, false);
	}
}

void SDLGpuRenderer::initialize() {
	arx_assert(m_device != nullptr);
	createShaders();
	createPostProcessPipelines();
	createDummyTexture();
	ensureGpuBuffers(16 * 1024 * 1024, 4 * 1024 * 1024);
	prewarmPipelines();
	
	m_frameVertexData.reserve(16 * 1024 * 1024);
	m_frameIndexData.reserve(1024 * 1024);
	m_clears.reserve(16);
	m_draws.reserve(4096);
	m_commands.reserve(4096);
}

void SDLGpuRenderer::beforeResize(bool wasOrIsFullscreen) {
	if(wasOrIsFullscreen && isInitialized()) {
		shutdown();
	}
}

void SDLGpuRenderer::afterResize() {
	if(!isInitialized()) {
		m_TextureStages.resize(3);
		for(size_t i = 0; i < m_TextureStages.size(); ++i) {
			m_TextureStages[i] = std::make_unique<SDLGpuTextureStage>(static_cast<unsigned int>(i));
		}
		m_maxAnisotropy = 1.f;
		setMaxAnisotropy(float(config.video.maxAnisotropicFiltering));
		onRendererInit();
	}
	int pw = 0, ph = 0;
	SDL_GetWindowSizeInPixels(m_window, &pw, &ph);
	if(pw > 0 && ph > 0) {
		ensureRenderTargets(u32(pw), u32(ph));
	}
}

void SDLGpuRenderer::shutdown() {
	arx_assert(isInitialized());
	onRendererShutdown();
	m_TextureStages.clear();
	resetFrameState();
}

void SDLGpuRenderer::setRemasterGraphics(bool enabled) {
	m_requestedPostProcess = enabled;
}

void SDLGpuRenderer::ensureRenderTargets(u32 width, u32 height) {
	m_postProcessEnabled = m_hdrSupported && m_requestedPostProcess && !g_disablePostProcess;
	if(width == 0 || height == 0) {
		return;
	}
	const bool needHdrTargets = m_postProcessEnabled && !m_hdrTarget;
	if(m_colorTarget && m_depthTarget && !needHdrTargets && m_targetWidth == width && m_targetHeight == height) {
		return;
	}
	releaseRenderTargets();
	
	auto makeTex = [&](u32 w, u32 h, SDL_GPUTextureFormat fmt, SDL_GPUTextureUsageFlags usage) -> SDL_GPUTexture * {
		SDL_GPUTextureCreateInfo info = { };
		info.type = SDL_GPU_TEXTURETYPE_2D;
		info.format = fmt;
		info.usage = usage;
		info.width = std::max<u32>(u32(1), w);
		info.height = std::max<u32>(u32(1), h);
		info.layer_count_or_depth = 1;
		info.num_levels = 1;
		info.sample_count = SDL_GPU_SAMPLECOUNT_1;
		return SDL_CreateGPUTexture(m_device, &info);
	};
	
	const SDL_GPUTextureUsageFlags colorUsage =
		SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	const SDL_GPUTextureUsageFlags depthUsage =
		SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET
		| (m_depthSampleable ? SDL_GPU_TEXTUREUSAGE_SAMPLER : 0u);
	
	m_colorTarget = makeTex(width, height, m_colorFormat, colorUsage);
	m_depthTarget = makeTex(width, height, m_depthFormat, depthUsage);
	
	m_halfWidth = std::max<u32>(u32(1), width / u32(2));
	m_halfHeight = std::max<u32>(u32(1), height / u32(2));
	m_quarterWidth = std::max<u32>(u32(1), width / u32(4));
	m_quarterHeight = std::max<u32>(u32(1), height / u32(4));
	
	if(m_postProcessEnabled) {
		m_hdrTarget = makeTex(width, height, m_hdrFormat, colorUsage);
		m_aoTarget = makeTex(m_halfWidth, m_halfHeight, SDL_GPU_TEXTUREFORMAT_R8_UNORM, colorUsage);
		m_aoBlurTemp = makeTex(m_halfWidth, m_halfHeight, SDL_GPU_TEXTUREFORMAT_R8_UNORM, colorUsage);
		m_volTarget = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		m_volBlurTemp = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		m_volUpscaled = makeTex(m_halfWidth, m_halfHeight, m_hdrFormat, colorUsage);
		m_bloomNearA = makeTex(m_halfWidth, m_halfHeight, m_hdrFormat, colorUsage);
		m_bloomNearB = makeTex(m_halfWidth, m_halfHeight, m_hdrFormat, colorUsage);
		m_bloomWideA = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		m_bloomWideB = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		if(m_depthSampleable) {
			// 6x4 tiles of 512x512 = 4 omnidirectional shadow-casting point lights (6 faces each)
			m_shadowAtlas = makeTex(3072u, 2048u, m_depthFormat, depthUsage);
		}
	}
	
	m_targetWidth = width;
	m_targetHeight = height;
	m_hasRenderedOffscreen = false;
}

void SDLGpuRenderer::releaseRenderTargets() {
	if(!m_device) {
		return;
	}
	auto rel = [&](SDL_GPUTexture * & t) {
		if(t) {
			SDL_ReleaseGPUTexture(m_device, t);
			t = nullptr;
		}
	};
	rel(m_hdrTarget);
	rel(m_colorTarget);
	rel(m_depthTarget);
	rel(m_shadowAtlas);
	rel(m_aoTarget);
	rel(m_aoBlurTemp);
	rel(m_volTarget);
	rel(m_volBlurTemp);
	rel(m_volUpscaled);
	rel(m_bloomNearA);
	rel(m_bloomNearB);
	rel(m_bloomWideA);
	rel(m_bloomWideB);
	m_targetWidth = 0;
	m_targetHeight = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_quarterWidth = 0;
	m_quarterHeight = 0;
	m_hasRenderedOffscreen = false;
}

void SDLGpuRenderer::ensureGpuBuffers(u32 vertexBytes, u32 indexBytes) {
	if(vertexBytes > m_vertexBufCapacity) {
		u32 newCap = std::max<u32>(vertexBytes, std::max<u32>(m_vertexBufCapacity * u32(2), u32(16 * 1024 * 1024)));
		if(m_vertexGpuBuf) SDL_ReleaseGPUBuffer(m_device, m_vertexGpuBuf);
		if(m_vertexTransferBuf) SDL_ReleaseGPUTransferBuffer(m_device, m_vertexTransferBuf);
		
		SDL_GPUBufferCreateInfo bInfo = { };
		bInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
		bInfo.size = newCap;
		m_vertexGpuBuf = SDL_CreateGPUBuffer(m_device, &bInfo);
		
		SDL_GPUTransferBufferCreateInfo tbInfo = { };
		tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tbInfo.size = newCap;
		m_vertexTransferBuf = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
		m_vertexBufCapacity = newCap;
	}
	if(indexBytes > m_indexBufCapacity) {
		u32 newCap = std::max<u32>(indexBytes, std::max<u32>(m_indexBufCapacity * u32(2), u32(4 * 1024 * 1024)));
		if(m_indexGpuBuf) SDL_ReleaseGPUBuffer(m_device, m_indexGpuBuf);
		if(m_indexTransferBuf) SDL_ReleaseGPUTransferBuffer(m_device, m_indexTransferBuf);
		
		SDL_GPUBufferCreateInfo bInfo = { };
		bInfo.usage = SDL_GPU_BUFFERUSAGE_INDEX;
		bInfo.size = newCap;
		m_indexGpuBuf = SDL_CreateGPUBuffer(m_device, &bInfo);
		
		SDL_GPUTransferBufferCreateInfo tbInfo = { };
		tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tbInfo.size = newCap;
		m_indexTransferBuf = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
		m_indexBufCapacity = newCap;
	}
}

void SDLGpuRenderer::SetViewMatrix(const glm::mat4x4 & matView) {
	m_view = matView;
}

void SDLGpuRenderer::SetProjectionMatrix(const glm::mat4x4 & matProj) {
	m_projection = matProj;
}

void SDLGpuRenderer::ReleaseAllTextures() {
	m_pendingTextureUploads.clear();
	for(SDLGpuTexture & tex : m_textures) {
		tex.destroy();
	}
}

void SDLGpuRenderer::RestoreAllTextures() {
	for(SDLGpuTexture & tex : m_textures) {
		tex.restore();
	}
}

void SDLGpuRenderer::reloadColorKeyTextures() {
	for(SDLGpuTexture & tex : m_textures) {
		if(tex.hasColorKey()) {
			tex.restore();
		}
	}
}

Texture * SDLGpuRenderer::createTexture() {
	SDLGpuTexture * tex = new SDLGpuTexture(this);
	m_textures.push_back(*tex);
	return tex;
}

void SDLGpuRenderer::queueTextureUpload(SDLGpuTexture * texture) {
	m_pendingTextureUploads.push_back(texture);
}

void SDLGpuRenderer::onTextureDestroyed(SDLGpuTexture * texture) {
	if(texture->is_linked()) {
		m_textures.erase(m_textures.iterator_to(*texture));
	}
	m_pendingTextureUploads.erase(
		std::remove(m_pendingTextureUploads.begin(), m_pendingTextureUploads.end(), texture),
		m_pendingTextureUploads.end());
	for(DrawCmd & draw : m_draws) {
		for(int i = 0; i < 3; i++) {
			if(draw.textures[i] == texture) {
				draw.textures[i] = nullptr;
			}
		}
	}
	for(auto & stage : m_TextureStages) {
		if(stage && stage->getTexture() == texture) {
			stage->resetTexture();
		}
	}
}

void SDLGpuRenderer::SetViewport(const Rect & viewport) {
	m_viewport = viewport;
}

void SDLGpuRenderer::SetScissor(const Rect & rect) {
	m_scissor = rect;
}

void SDLGpuRenderer::Clear(BufferFlags bufferFlags, Color clearColor, float clearDepth,
                           size_t nrects, Rect * rects) {
	bool doColor = (bufferFlags & ColorBuffer) != 0;
	bool doDepth = (bufferFlags & DepthBuffer) != 0;
	if(!doColor && !doDepth) {
		return;
	}
	
	if(nrects > 0 && rects != nullptr) {
		// Sub-rectangle clear via solid TexturedVertex quads inside current render pass
		RenderState savedState = m_state;
		Texture * savedTex0 = GetTexture(0);
		TextureStage::TextureOp savedColorOp = static_cast<SDLGpuTextureStage *>(GetTextureStage(0))->getColorOp();
		TextureStage::TextureOp savedAlphaOp = static_cast<SDLGpuTextureStage *>(GetTextureStage(0))->getAlphaOp();
		
		RenderState clearState;
		clearState.setDepthTest(false);
		clearState.setDepthWrite(doDepth);
		clearState.disableBlend();
		if(!doColor) {
			// Keep existing color by blending Zero/One
			clearState.setBlend(BlendZero, BlendOne);
		}
		m_state = clearState;
		GetTextureStage(0)->setColorOp(TextureStage::OpDisable);
		GetTextureStage(0)->setAlphaOp(TextureStage::OpDisable);
		
		ColorRGBA col = clearColor.toRGBA();
		for(size_t i = 0; i < nrects; i++) {
			const Rect & r = rects[i];
			TexturedVertex quad[4];
			quad[0] = TexturedVertex(Vec3f(float(r.left), float(r.top), clearDepth), 1.f, col, Vec2f(0.f));
			quad[1] = TexturedVertex(Vec3f(float(r.right), float(r.top), clearDepth), 1.f, col, Vec2f(0.f));
			quad[2] = TexturedVertex(Vec3f(float(r.right), float(r.bottom), clearDepth), 1.f, col, Vec2f(0.f));
			quad[3] = TexturedVertex(Vec3f(float(r.left), float(r.bottom), clearDepth), 1.f, col, Vec2f(0.f));
			unsigned short idx[6] = { 0, 1, 2, 0, 2, 3 };
			recordDraw(LayoutTL, TriangleList, quad, sizeof(TexturedVertex), 4, idx, 6);
		}
		
		m_state = savedState;
		GetTextureStage(0)->setTexture(savedTex0);
		GetTextureStage(0)->setColorOp(savedColorOp);
		GetTextureStage(0)->setAlphaOp(savedAlphaOp);
		return;
	}
	
	Color4f cf(clearColor);
	ClearCmd cmd;
	cmd.clearColor = doColor;
	cmd.clearDepth = doDepth;
	cmd.inHdr = m_in3DScene && m_postProcessEnabled;
	if(cmd.inHdr) {
		// Linearize clear color to match linear HDR scene rendering
		cmd.color = SDL_FColor{
			srgbChannelToLinear(cf.r),
			srgbChannelToLinear(cf.g),
			srgbChannelToLinear(cf.b),
			cf.a
		};
	} else {
		cmd.color = SDL_FColor{ cf.r, cf.g, cf.b, cf.a };
	}
	cmd.depth = clearDepth;
	u32 idx = u32(m_clears.size());
	m_clears.push_back(cmd);
	m_commands.push_back({ FrameCommand::CmdClear, idx });
}

void SDLGpuRenderer::begin3DScene() {
	if(m_postProcessEnabled) {
		m_in3DScene = true;
	}
}

void SDLGpuRenderer::end3DScene() {
	if(m_in3DScene) {
		m_sceneView = m_view;
		m_sceneProjection = m_projection;
		m_sceneCameraPos = g_camera ? g_camera->m_pos : Vec3f(glm::inverse(m_view)[3]);
		m_commands.push_back({ FrameCommand::CmdEnd3DScene, 0u });
		m_in3DScene = false;
	}
}

void SDLGpuRenderer::SetFogColor(Color color) {
	m_fogColor = color;
}

void SDLGpuRenderer::SetFogParams(float fogStart, float fogEnd) {
	m_fogStart = fogStart;
	m_fogEnd = fogEnd;
}

void SDLGpuRenderer::SetAntialiasing(bool enable) {
	ARX_UNUSED(enable);
}

void SDLGpuRenderer::SetFillMode(FillMode mode) {
	m_fillMode = mode;
}

void SDLGpuRenderer::setMaxAnisotropy(float value) {
	m_maxAnisotropy = glm::clamp(value, 1.f, m_maxSupportedAnisotropy);
}

std::unique_ptr<VertexBuffer<TexturedVertex>> SDLGpuRenderer::createVertexBufferTL(size_t capacity,
                                                                                   BufferUsage usage) {
	ARX_UNUSED(usage);
	return std::make_unique<SDLGpuVertexBuffer<TexturedVertex>>(this, capacity);
}

std::unique_ptr<VertexBuffer<SMY_VERTEX>> SDLGpuRenderer::createVertexBuffer(size_t capacity,
                                                                             BufferUsage usage) {
	ARX_UNUSED(usage);
	return std::make_unique<SDLGpuVertexBuffer<SMY_VERTEX>>(this, capacity);
}

std::unique_ptr<VertexBuffer<SMY_VERTEX3>> SDLGpuRenderer::createVertexBuffer3(size_t capacity,
                                                                               BufferUsage usage) {
	ARX_UNUSED(usage);
	return std::make_unique<SDLGpuVertexBuffer<SMY_VERTEX3>>(this, capacity);
}

void SDLGpuRenderer::drawIndexed(Primitive primitive, const TexturedVertex * vertices, size_t nvertices,
                                 unsigned short * indices, size_t nindices) {
	if(nvertices == 0 || nindices == 0) {
		return;
	}
	recordDraw(LayoutTL, primitive, vertices, sizeof(TexturedVertex), nvertices, indices, nindices);
}

float SDLGpuRenderer::clampStageLodBias(float rawBias) const {
	if(m_maxAnisotropy >= 4.f) {
		return glm::clamp(rawBias, -0.35f, 0.5f);
	}
	return rawBias;
}

u32 SDLGpuRenderer::makeSamplerKey(TextureStage::WrapMode wrapMode,
                                   TextureStage::FilterMode minFilter,
                                   TextureStage::FilterMode magFilter,
                                   bool hasMipmaps, float lodBias) const {
	u32 wrap = u32(wrapMode) & 0x3u;
	u32 minF = u32(minFilter) & 0x1u;
	u32 magF = u32(magFilter) & 0x1u;
	u32 hasMip = hasMipmaps ? 1u : 0u;
	u32 aniso = u32(glm::clamp(int(std::lround(m_maxAnisotropy)), 1, 16)) & 0x1Fu;
	s32 biasQ = glm::clamp(int(std::lround(lodBias * 4.f)), -32, 31) + 32;
	return wrap | (minF << 2) | (magF << 3) | (hasMip << 4) | (aniso << 5) | (u32(biasQ & 0x3F) << 10);
}

SDL_GPUSampler * SDLGpuRenderer::getOrCreateSampler(u32 key, TextureStage::WrapMode wrap,
                                                    TextureStage::FilterMode minF,
                                                    TextureStage::FilterMode magF,
                                                    bool hasMipmaps, float lodBias) {
	auto it = m_samplers.find(key);
	if(it != m_samplers.end()) {
		return it->second;
	}
	
	SDL_GPUSamplerCreateInfo info = { };
	info.min_filter = mapFilterMode(minF);
	info.mag_filter = mapFilterMode(magF);
	info.mipmap_mode = (minF == TextureStage::FilterLinear)
	                   ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR
	                   : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
	info.address_mode_u = mapWrapMode(wrap);
	info.address_mode_v = mapWrapMode(wrap);
	info.address_mode_w = mapWrapMode(wrap);
	info.mip_lod_bias = lodBias;
	info.min_lod = 0.f;
	info.max_lod = hasMipmaps ? 1000.f : 0.f;
	info.enable_anisotropy = hasMipmaps && (m_maxAnisotropy > 1.f);
	info.max_anisotropy = m_maxAnisotropy;
	
	SDL_GPUSampler * sampler = SDL_CreateGPUSampler(m_device, &info);
	if(!sampler) {
		LogError << "SDL_CreateGPUSampler failed: " << SDL_GetError();
		return nullptr;
	}
	m_samplers.emplace(key, sampler);
	return sampler;
}

void SDLGpuRenderer::recordDraw(VertexLayout layout, Primitive primitive, const void * vertices,
                                size_t vertexStride, size_t nvertices,
                                const unsigned short * indices, size_t nindices) {
	if(!vertices || nvertices == 0 || !isInitialized()) {
		return;
	}
	
	// Align vertex offset to 16 bytes for clean GPU reads
	size_t alignedOffset = (m_frameVertexData.size() + 15u) & ~size_t(15u);
	size_t byteSize = nvertices * vertexStride;
	m_frameVertexData.resize(alignedOffset + byteSize);
	std::memcpy(m_frameVertexData.data() + alignedOffset, vertices, byteSize);
	
	DrawCmd cmd = { };
	cmd.layout = layout;
	cmd.fillMode = m_fillMode;
	cmd.state = m_state;
	cmd.inHdr = m_in3DScene && m_postProcessEnabled;
	cmd.viewport = m_viewport;
	cmd.scissor = m_scissor;
	cmd.vertexByteOffset = u32(alignedOffset);
	cmd.vertexCount = u32(nvertices);
	cmd.hasWorldBounds = false;
	if(cmd.inHdr && (layout == LayoutSMY || layout == LayoutSMY3)) {
		const u8 * ptr = static_cast<const u8 *>(vertices);
		glm::vec3 bmin(std::numeric_limits<float>::max());
		glm::vec3 bmax(std::numeric_limits<float>::lowest());
		for(size_t vi = 0; vi < nvertices; vi++) {
			Vec3f p;
			std::memcpy(&p, ptr + vi * vertexStride, sizeof(Vec3f));
			bmin.x = std::min(bmin.x, p.x);
			bmin.y = std::min(bmin.y, p.y);
			bmin.z = std::min(bmin.z, p.z);
			bmax.x = std::max(bmax.x, p.x);
			bmax.y = std::max(bmax.y, p.y);
			bmax.z = std::max(bmax.z, p.z);
		}
		if(bmin.x <= bmax.x) {
			cmd.hasWorldBounds = true;
			cmd.aabbMin = bmin;
			cmd.aabbMax = bmax;
		}
	}
	
	// Convert TriangleFan to TriangleList with u32 indices
	if(primitive == TriangleFan) {
		cmd.topology = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		cmd.indexed = true;
		cmd.firstIndex = u32(m_frameIndexData.size());
		if(indices && nindices >= 3) {
			for(size_t i = 1; i + 1 < nindices; i++) {
				m_frameIndexData.push_back(u32(indices[0]));
				m_frameIndexData.push_back(u32(indices[i]));
				m_frameIndexData.push_back(u32(indices[i + 1]));
			}
		} else if(!indices && nvertices >= 3) {
			for(size_t i = 1; i + 1 < nvertices; i++) {
				m_frameIndexData.push_back(0u);
				m_frameIndexData.push_back(u32(i));
				m_frameIndexData.push_back(u32(i + 1));
			}
		} else {
			return;
		}
		cmd.indexCount = u32(m_frameIndexData.size()) - cmd.firstIndex;
	} else {
		switch(primitive) {
			case TriangleList:  cmd.topology = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST; break;
			case TriangleStrip: cmd.topology = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP; break;
			case LineList:      cmd.topology = SDL_GPU_PRIMITIVETYPE_LINELIST; break;
			case LineStrip:     cmd.topology = SDL_GPU_PRIMITIVETYPE_LINESTRIP; break;
			default:            cmd.topology = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST; break;
		}
		if(indices && nindices > 0) {
			cmd.indexed = true;
			cmd.firstIndex = u32(m_frameIndexData.size());
			cmd.indexCount = u32(nindices);
			m_frameIndexData.reserve(m_frameIndexData.size() + nindices);
			for(size_t i = 0; i < nindices; i++) {
				m_frameIndexData.push_back(u32(indices[i]));
			}
		} else {
			cmd.indexed = false;
			cmd.firstIndex = 0;
			cmd.indexCount = 0;
		}
	}
	
	// Capture vertex uniforms (cache matrix product & inverse across draws sharing the same camera transform)
	float vw = float(std::max<int>(1, int(m_viewport.width())));
	float vh = float(std::max<int>(1, int(m_viewport.height())));
	static glm::mat4 s_lastView(0.f);
	static glm::mat4 s_lastProj(0.f);
	static glm::mat4 s_cachedVP(1.f);
	static glm::mat4 s_cachedInvVP(1.f);
	if(m_view != s_lastView || m_projection != s_lastProj) {
		s_lastView = m_view;
		s_lastProj = m_projection;
		s_cachedVP = m_projection * m_view;
		s_cachedInvVP = glm::inverse(s_cachedVP);
	}
	cmd.vsUniforms.viewProj = s_cachedVP;
	cmd.vsUniforms.view = m_view;
	cmd.vsUniforms.invViewProj = s_cachedInvVP;
	cmd.vsUniforms.viewportScale = glm::vec4(2.f / vw, -2.f / vh, -1.f + 1.f / vw, 1.f - 1.f / vh);
	
	// Capture fragment uniforms & resolve alpha cutout / blend overrides matching OpenGLRenderer
	Color4f fogCf(m_fogColor);
	if(cmd.inHdr && m_state.getFog()) {
		m_sceneHadFog = true;
	}
	cmd.fsUniforms.fogColor = glm::vec4(fogCf.r, fogCf.g, fogCf.b, m_state.getFog() ? 1.f : 0.f);
	
	float alphaThreshold = -1.f;
	if(m_state.getAlphaCutout()) {
		BlendingFactor bSrc = m_state.getBlendSrc();
		BlendingFactor bDst = m_state.getBlendDst();
		if(bSrc == BlendOne && bDst == BlendZero) {
			alphaThreshold = 0.5f;
		} else if(bSrc == BlendOne && bDst == BlendOne) {
			cmd.state.setBlend(BlendSrcAlpha, BlendOne);
			alphaThreshold = 0.f;
		} else if(bSrc == BlendSrcAlpha || bDst == BlendInvSrcAlpha) {
			alphaThreshold = 0.f;
		} else {
			alphaThreshold = 0.5f;
		}
	}
	cmd.fsUniforms.fogParams = glm::vec4(m_fogStart, m_fogEnd, alphaThreshold, m_gamma);
	
	u32 intensityMask = 0;
	u32 colorOps[3] = { 0, 0, 0 };
	u32 alphaOps[3] = { 0, 0, 0 };
	
	cmd.pbrSamplerKey = 0;
	for(size_t i = 0; i < 3; i++) {
		cmd.textures[i] = nullptr;
		cmd.samplerKeys[i] = 0;
		if(i < m_TextureStages.size()) {
			auto * stage = static_cast<SDLGpuTextureStage *>(m_TextureStages[i].get());
			auto * tex = static_cast<SDLGpuTexture *>(stage->getTexture());
			colorOps[i] = u32(stage->getColorOp());
			alphaOps[i] = u32(stage->getAlphaOp());
			if(tex) {
				cmd.textures[i] = tex;
				if(tex->isIntensity()) {
					intensityMask |= (1u << i);
				}
				if(tex->isHardwareSrgb()) {
					intensityMask |= (256u << i);
				}
				if(i == 0) {
					if(tex->hasNormalMap()) {
						intensityMask |= 8u;
					}
					if(tex->hasOrmMap()) {
						intensityMask |= 16u;
					}
					// Pack SurfaceKind (0..7) into bits 5..7 of stageColorOps.w
					intensityMask |= (u32(tex->getSurfaceKind()) & 7u) << 5u;
				}
			} else {
				// No texture bound on this stage — disable it (matches GLTextureStage behavior)
				colorOps[i] = 0;
				alphaOps[i] = 0;
			}
			bool hasMip = tex && (tex->getMipLevels() > 1);
			float effBias = clampStageLodBias(stage->getMipMapLODBias());
			cmd.samplerKeys[i] = makeSamplerKey(stage->getWrapMode(), stage->getMinFilter(),
			                                    stage->getMagFilter(), hasMip, effBias);
			getOrCreateSampler(cmd.samplerKeys[i], stage->getWrapMode(),
			                   stage->getMinFilter(), stage->getMagFilter(),
			                   hasMip, effBias);
			if(i == 0) {
				bool pbrHasMip = tex && ((tex->getNormalMipLevels() > 1) || (tex->getOrmMipLevels() > 1));
				cmd.pbrSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                   TextureStage::FilterLinear, pbrHasMip, 0.f);
				getOrCreateSampler(cmd.pbrSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   pbrHasMip, 0.f);
			}
		}
	}
	
	u32 hdrMode = 0u;
	if(cmd.inHdr) {
		BlendingFactor finalSrc = cmd.state.getBlendSrc();
		BlendingFactor finalDst = cmd.state.getBlendDst();
		bool isAdditive = (finalDst == BlendOne) && (finalSrc == BlendOne || finalSrc == BlendSrcAlpha || finalSrc == BlendSrcColor);
		hdrMode = isAdditive ? 2u : 1u;
	}
	
	cmd.fsUniforms.stageColorOps = glm::uvec4(colorOps[0], colorOps[1], colorOps[2], intensityMask);
	cmd.fsUniforms.stageAlphaOps = glm::uvec4(alphaOps[0], alphaOps[1], alphaOps[2], hdrMode);
	
	u32 drawIdx = u32(m_draws.size());
	m_draws.push_back(cmd);
	m_commands.push_back({ FrameCommand::CmdDraw, drawIdx });
}

SDL_GPUGraphicsPipeline * SDLGpuRenderer::getOrCreatePipeline(VertexLayout layout,
                                                              SDL_GPUPrimitiveType topology,
                                                              FillMode fillMode,
                                                              RenderState state,
                                                              bool inHdr) {
	// Pack pipeline key into u64
	u64 key = u64(layout)
	        | (u64(topology) << 3)
	        | (u64(fillMode == FillWireframe ? 1 : 0) << 6)
	        | (u64(state.getCull() ? 1 : 0) << 7)
	        | (u64(state.getDepthTest() ? 1 : 0) << 8)
	        | (u64(state.getDepthWrite() ? 1 : 0) << 9)
	        | (u64(state.getDepthOffset() & 0x1Fu) << 10)
	        | (u64(state.getBlendSrc()) << 16)
	        | (u64(state.getBlendDst()) << 20)
	        | (u64(inHdr ? 1 : 0) << 24);
	
	auto it = m_pipelines.find(key);
	if(it != m_pipelines.end()) {
		return it->second;
	}
	
	SDL_GPUVertexBufferDescription vbDesc = { };
	vbDesc.slot = 0;
	vbDesc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
	vbDesc.instance_step_rate = 0;
	
	SDL_GPUVertexAttribute attrs[6] = { };
	Uint32 numAttrs = 0;
	SDL_GPUShader * vs = nullptr;
	
	switch(layout) {
		case LayoutTL:
			vs = m_vsTL;
			vbDesc.pitch = sizeof(TexturedVertex);
			attrs[0] = { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, Uint32(offsetof(TexturedVertex, p)) };
			attrs[1] = { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(TexturedVertex, color)) };
			attrs[2] = { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(TexturedVertex, uv)) };
			attrs[3] = { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(TexturedVertex, norm)) };
			numAttrs = 4;
			break;
		case LayoutSMY:
			vs = m_vsSMY;
			vbDesc.pitch = sizeof(SMY_VERTEX);
			attrs[0] = { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(SMY_VERTEX, p)) };
			attrs[1] = { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(SMY_VERTEX, color)) };
			attrs[2] = { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(SMY_VERTEX, uv)) };
			attrs[3] = { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(SMY_VERTEX, norm)) };
			numAttrs = 4;
			break;
		case LayoutSMY3:
			vs = m_vsSMY3;
			vbDesc.pitch = sizeof(SMY_VERTEX3);
			attrs[0] = { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(SMY_VERTEX3, p)) };
			attrs[1] = { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, Uint32(offsetof(SMY_VERTEX3, color)) };
			attrs[2] = { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(SMY_VERTEX3, uv)) };
			attrs[3] = { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(SMY_VERTEX3, uv) + sizeof(Vec2f)) };
			attrs[4] = { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(SMY_VERTEX3, uv) + 2 * sizeof(Vec2f)) };
			attrs[5] = { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(SMY_VERTEX3, norm)) };
			numAttrs = 6;
			break;
	}
	
	SDL_GPUColorTargetDescription colorTargetDesc = { };
	colorTargetDesc.format = inHdr ? m_hdrFormat : m_colorFormat;
	BlendingFactor bSrc = state.getBlendSrc();
	BlendingFactor bDst = state.getBlendDst();
	bool enableBlend = !(bSrc == BlendOne && bDst == BlendZero);
	colorTargetDesc.blend_state.enable_blend = enableBlend;
	colorTargetDesc.blend_state.src_color_blendfactor = mapBlendFactor(bSrc);
	colorTargetDesc.blend_state.dst_color_blendfactor = mapBlendFactor(bDst);
	colorTargetDesc.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
	colorTargetDesc.blend_state.src_alpha_blendfactor = mapBlendFactor(bSrc);
	colorTargetDesc.blend_state.dst_alpha_blendfactor = mapBlendFactor(bDst);
	colorTargetDesc.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
	colorTargetDesc.blend_state.enable_color_write_mask = false;
	
	SDL_GPUGraphicsPipelineCreateInfo info = { };
	info.vertex_shader = vs;
	info.fragment_shader = m_fsLegacy;
	info.vertex_input_state.vertex_buffer_descriptions = &vbDesc;
	info.vertex_input_state.num_vertex_buffers = 1;
	info.vertex_input_state.vertex_attributes = attrs;
	info.vertex_input_state.num_vertex_attributes = numAttrs;
	info.primitive_type = topology;
	
	info.rasterizer_state.fill_mode = (fillMode == FillWireframe)
	                                  ? SDL_GPU_FILLMODE_LINE
	                                  : SDL_GPU_FILLMODE_FILL;
	info.rasterizer_state.cull_mode = state.getCull() ? SDL_GPU_CULLMODE_BACK : SDL_GPU_CULLMODE_NONE;
	info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
	if(state.getDepthOffset() != 0) {
		float bias = -float(state.getDepthOffset());
		info.rasterizer_state.enable_depth_bias = true;
		info.rasterizer_state.depth_bias_constant_factor = bias;
		info.rasterizer_state.depth_bias_slope_factor = bias;
		info.rasterizer_state.depth_bias_clamp = 0.f;
	}
	info.rasterizer_state.enable_depth_clip = true;
	
	info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
	
	// In SDL_GPU, depth write requires enable_depth_test = true
	bool depthTest = state.getDepthTest();
	bool depthWrite = state.getDepthWrite();
	info.depth_stencil_state.enable_depth_test = depthTest || depthWrite;
	info.depth_stencil_state.enable_depth_write = depthWrite;
	info.depth_stencil_state.compare_op = depthTest
	                                      ? SDL_GPU_COMPAREOP_LESS_OR_EQUAL
	                                      : SDL_GPU_COMPAREOP_ALWAYS;
	info.depth_stencil_state.enable_stencil_test = false;
	
	info.target_info.color_target_descriptions = &colorTargetDesc;
	info.target_info.num_color_targets = 1;
	info.target_info.depth_stencil_format = m_depthFormat;
	info.target_info.has_depth_stencil_target = true;
	
	SDL_GPUGraphicsPipeline * pipe = SDL_CreateGPUGraphicsPipeline(m_device, &info);
	if(!pipe) {
		LogError << "SDL_CreateGPUGraphicsPipeline failed: " << SDL_GetError();
		return nullptr;
	}
	m_pipelines.emplace(key, pipe);
	return pipe;
}

void SDLGpuRenderer::flushPendingTextureUploads(SDL_GPUCommandBuffer * cmdBuf) {
	if(m_pendingTextureUploads.empty()) {
		return;
	}
	
	// Textures drawn in this frame always upload immediately; offscreen preloads stream smoothly at <= 24 MB/frame
	std::unordered_set<SDLGpuTexture *> neededNow;
	if(m_hasRenderedOffscreen && m_pendingTextureUploads.size() > 8) {
		neededNow.reserve(m_draws.size() * 2);
		for(const DrawCmd & d : m_draws) {
			for(SDLGpuTexture * t : d.textures) {
				if(t && t->isPendingUpload()) {
					neededNow.insert(t);
				}
			}
		}
	}
	
	constexpr size_t kStreamingBudgetBytes = 24u * 1024u * 1024u;
	std::vector<SDLGpuTexture *> batch;
	std::vector<SDLGpuTexture *> deferred;
	batch.reserve(m_pendingTextureUploads.size());
	
	auto calcTexBytes = [](const SDLGpuTexture * tex, size_t base) -> size_t {
		size_t b = base;
		if(tex->getHandle() && !tex->getStagingRgba().empty()) {
			b = (b + 15u) & ~size_t(15u);
			b += tex->getStagingRgba().size();
		}
		if(tex->getNormalHandle() && !tex->getNormalStagingRgba().empty()) {
			b = (b + 15u) & ~size_t(15u);
			b += tex->getNormalStagingRgba().size();
		}
		if(tex->getOrmHandle() && !tex->getOrmStagingRgba().empty()) {
			b = (b + 15u) & ~size_t(15u);
			b += tex->getOrmStagingRgba().size();
		}
		return b;
	};
	
	size_t totalBytes = 0;
	// Pass 1: all textures actively referenced by draw calls in this frame
	if(!neededNow.empty()) {
		for(SDLGpuTexture * tex : m_pendingTextureUploads) {
			if(tex && tex->isPendingUpload() && neededNow.find(tex) != neededNow.end()) {
				totalBytes = calcTexBytes(tex, totalBytes);
				batch.push_back(tex);
			}
		}
	}
	// Pass 2: background / newly preloaded textures within frame streaming budget
	for(SDLGpuTexture * tex : m_pendingTextureUploads) {
		if(!tex || !tex->isPendingUpload()) {
			continue;
		}
		if(!neededNow.empty() && neededNow.find(tex) != neededNow.end()) {
			continue;
		}
		const size_t nextBytes = calcTexBytes(tex, totalBytes);
		if(!m_hasRenderedOffscreen || batch.empty() || nextBytes <= kStreamingBudgetBytes) {
			totalBytes = nextBytes;
			batch.push_back(tex);
		} else {
			deferred.push_back(tex);
		}
	}
	
	if(totalBytes == 0) {
		for(SDLGpuTexture * tex : batch) {
			tex->clearPendingUpload();
			tex->releaseStagingRgba();
		}
		m_pendingTextureUploads = std::move(deferred);
		return;
	}
	
	if(totalBytes > m_texUploadTransferCapacity || !m_texUploadTransferBuf) {
		u32 newCap = std::max<u32>(u32(totalBytes),
		                           std::max<u32>(m_texUploadTransferCapacity * u32(2), u32(32u * 1024u * 1024u)));
		if(m_texUploadTransferBuf) {
			SDL_ReleaseGPUTransferBuffer(m_device, m_texUploadTransferBuf);
			m_texUploadTransferBuf = nullptr;
		}
		SDL_GPUTransferBufferCreateInfo tbInfo = { };
		tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tbInfo.size = newCap;
		m_texUploadTransferBuf = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
		if(!m_texUploadTransferBuf) {
			LogError << "SDL_CreateGPUTransferBuffer for textures failed: " << SDL_GetError();
			m_texUploadTransferCapacity = 0;
			m_pendingTextureUploads.clear();
			return;
		}
		m_texUploadTransferCapacity = newCap;
	}
	SDL_GPUTransferBuffer * tb = m_texUploadTransferBuf;
	
	u8 * mapped = static_cast<u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, true));
	struct UploadEntry {
		SDL_GPUTexture * handle;
		u32 w;
		u32 h;
		u32 mipLevels;
		u32 offset;
	};
	std::vector<UploadEntry> uploads;
	uploads.reserve(batch.size() * 3);
	
	size_t cursor = 0;
	auto stageOne = [&](SDL_GPUTexture * handle, u32 w, u32 h, u32 mips, const std::vector<u8> & rgba) {
		if(handle && !rgba.empty() && w > 0 && h > 0) {
			cursor = (cursor + 15u) & ~size_t(15u);
			std::memcpy(mapped + cursor, rgba.data(), rgba.size());
			uploads.push_back({ handle, w, h, mips, u32(cursor) });
			cursor += rgba.size();
		}
	};
	for(SDLGpuTexture * tex : batch) {
		stageOne(tex->getHandle(), u32(tex->getStoredSize().x), u32(tex->getStoredSize().y),
		         tex->getMipLevels(), tex->getStagingRgba());
		stageOne(tex->getNormalHandle(), u32(tex->getNormalSize().x), u32(tex->getNormalSize().y),
		         tex->getNormalMipLevels(), tex->getNormalStagingRgba());
		stageOne(tex->getOrmHandle(), u32(tex->getOrmSize().x), u32(tex->getOrmSize().y),
		         tex->getOrmMipLevels(), tex->getOrmStagingRgba());
	}
	SDL_UnmapGPUTransferBuffer(m_device, tb);
	
	SDL_GPUCopyPass * copyPass = SDL_BeginGPUCopyPass(cmdBuf);
	for(const UploadEntry & e : uploads) {
		SDL_GPUTextureTransferInfo src = { };
		src.transfer_buffer = tb;
		src.offset = e.offset;
		SDL_GPUTextureRegion dst = { };
		dst.texture = e.handle;
		dst.w = e.w;
		dst.h = e.h;
		dst.d = 1;
		SDL_UploadToGPUTexture(copyPass, &src, &dst, false);
	}
	SDL_EndGPUCopyPass(copyPass);
	
	for(const UploadEntry & e : uploads) {
		if(e.mipLevels > 1) {
			SDL_GenerateMipmapsForGPUTexture(cmdBuf, e.handle);
		}
	}
	for(SDLGpuTexture * tex : batch) {
		tex->clearPendingUpload();
		tex->releaseStagingRgba();
	}
	
	m_pendingTextureUploads = std::move(deferred);
}

void SDLGpuRenderer::gatherSceneLights() {
	m_lightUniforms = { };
	Vec3f camPos = m_sceneCameraPos;
	if(camPos == Vec3f(0.f) && g_camera) {
		camPos = g_camera->m_pos;
	}
	m_lightUniforms.cameraPosAndCount = glm::vec4(camPos.x, camPos.y, camPos.z, 0.f);
	m_lightUniforms.pbrParams = glm::vec4(m_postProcessEnabled ? 1.f : 0.f, 0.92f, 1.10f,
	                                      (m_postProcessEnabled && m_depthSampleable) ? 0.86f : 0.f);
	float timeSec = float(SDL_GetTicks()) * 0.001f;
	m_lightUniforms.envTime = glm::vec4(timeSec, 1.f, 1.f, 2.0f);
	for(int s = 0; s < 4; s++) {
		m_lightUniforms.shadowPosNear[s] = glm::vec4(0.f, 0.f, 0.f, 18.f);
		m_lightUniforms.shadowFarEn[s] = glm::vec4(600.f, 0.f, -1.f, 0.f);
	}
	if(!m_postProcessEnabled) {
		return;
	}
	
	struct Cand {
		const EERIE_LIGHT * light;
		float score;
		float shadowScore;
		bool isDynamic;
		bool isVolumetric;
		bool canCastShadow;
	};
	std::vector<Cand> cands;
	cands.reserve(96);
	
	auto consider = [&](const EERIE_LIGHT * l, bool isDyn) {
		if(!l || !l->m_exists || (l->extras & EXTRAS_OFF)) {
			return;
		}
		if(!isDyn) {
			// Lit EXTRAS_SEMIDYNAMIC static torches already spawn an active copy in g_dynamicLights
			if((l->extras & EXTRAS_SEMIDYNAMIC) || !l->m_ignitionStatus) {
				return;
			}
		}
		if(l->fallend <= 1.f || l->intensity <= 0.01f) {
			return;
		}
		Vec3f d = l->pos - camPos;
		float dist2 = glm::dot(d, d);
		float r = l->fallend + 750.f;
		if(dist2 > r * r) {
			return;
		}
		float score = dist2 / std::max(l->fallend * l->fallend * (isDyn ? 1.25f : 0.85f), 100.f);
		// Prioritize dynamic torches/fire/spells for the 4 real-time shadow atlas slots (.llf rooms already bake static shadows)
		float shadowScore = isDyn ? score : (score * 4.0f + 50.f);
		for(int p = 0; p < m_prevShadowCount; p++) {
			if(glm::distance(l->pos, m_prevShadowPositions[p]) < 35.f) {
				shadowScore *= 0.75f;
				break;
			}
		}
		bool isVol = isDyn || ((l->extras & (EXTRAS_SPAWNFIRE | EXTRAS_SPAWNSMOKE | EXTRAS_FIREPLACE | EXTRAS_FLARE)) != 0);
		bool canCast = !(l->extras & EXTRAS_NOCASTED) && l->fallend >= 95.f && l->intensity >= 0.22f;
		cands.push_back({ l, score, shadowScore, isDyn, isVol, canCast });
	};
	
	for(size_t i = 0; i < g_culledDynamicLightsCount; i++) {
		consider(g_culledDynamicLights[i], true);
	}
	for(const EERIE_LIGHT & sl : g_staticLights) {
		consider(&sl, false);
	}
	
	if(cands.size() > 32) {
		std::nth_element(cands.begin(), cands.begin() + 32, cands.end(),
		                 [](const Cand & a, const Cand & b) { return a.score < b.score; });
		cands.resize(32);
	}
	std::sort(cands.begin(), cands.end(),
	          [](const Cand & a, const Cand & b) { return a.score < b.score; });
	
	// Select up to 4 distinct omnidirectional shadow-casting lights with temporal hysteresis
	int assignedSlot[32];
	std::fill(std::begin(assignedSlot), std::end(assignedSlot), -1);
	Vec3f chosenShadowPos[4];
	int shadowSlotsUsed = 0;
	
	if(m_depthSampleable && !cands.empty()) {
		std::vector<u32> order(cands.size());
		for(u32 i = 0; i < u32(cands.size()); i++) {
			order[i] = i;
		}
		std::sort(order.begin(), order.end(),
		          [&](u32 a, u32 b) { return cands[a].shadowScore < cands[b].shadowScore; });
		
		for(u32 idx : order) {
			if(shadowSlotsUsed >= 4) {
				break;
			}
			const Cand & c = cands[idx];
			if(!c.canCastShadow) {
				continue;
			}
			bool distinct = true;
			for(int k = 0; k < shadowSlotsUsed; k++) {
				if(glm::distance(c.light->pos, chosenShadowPos[k]) < 70.f) {
					distinct = false;
					break;
				}
			}
			if(distinct) {
				assignedSlot[idx] = shadowSlotsUsed;
				chosenShadowPos[shadowSlotsUsed] = c.light->pos;
				shadowSlotsUsed++;
			}
		}
	}
	
	m_prevShadowCount = shadowSlotsUsed;
	for(int k = 0; k < shadowSlotsUsed; k++) {
		m_prevShadowPositions[k] = chosenShadowPos[k];
	}
	
	u32 count = 0;
	for(u32 idx = 0; idx < u32(cands.size()); idx++) {
		const Cand & c = cands[idx];
		const EERIE_LIGHT * l = c.light;
		glm::vec3 col(
			srgbChannelToLinear(l->rgb.r),
			srgbChannelToLinear(l->rgb.g),
			srgbChannelToLinear(l->rgb.b)
		);
		int slot = assignedSlot[idx];
		float fallstart = std::clamp(l->fallstart, 0.f, std::max(0.f, l->fallend - 1.f));
		
		m_lightUniforms.lights[count].posRadius = glm::vec4(l->pos.x, l->pos.y, l->pos.z, l->fallend);
		m_lightUniforms.lights[count].colorInt = glm::vec4(col.r, col.g, col.b, l->intensity);
		m_lightUniforms.lights[count].meta = glm::vec4(fallstart,
		                                               c.isDynamic ? 1.f : 0.f,
		                                               c.isVolumetric ? 1.f : 0.f,
		                                               float(slot));
		if(slot >= 0 && slot < 4) {
			float zNear = 18.f;
			float zFar = std::max(l->fallend, zNear + 50.f);
			m_lightUniforms.shadowPosNear[slot] = glm::vec4(l->pos.x, l->pos.y, l->pos.z, zNear);
			m_lightUniforms.shadowFarEn[slot] = glm::vec4(zFar, 1.f, float(count), c.isDynamic ? 1.f : 0.f);
		}
		count++;
	}
	m_lightUniforms.cameraPosAndCount.w = float(count);
}

void SDLGpuRenderer::renderShadowAtlas(SDL_GPUCommandBuffer * cmdBuf) {
	if(!m_shadowAtlas || !m_pipeShadowSMY || !m_pipeShadowSMY3 || !m_pipeShadowTL) {
		return;
	}
	bool anyShadow = false;
	for(int s = 0; s < 4; s++) {
		if(m_lightUniforms.shadowFarEn[s].y > 0.5f) {
			anyShadow = true;
			break;
		}
	}
	if(!anyShadow) {
		return;
	}
	
	// Collect opaque and alpha-cutout (grates/bars/chains) 3D shadow-casting draw indices
	std::vector<u32> casters;
	casters.reserve(m_draws.size());
	for(u32 i = 0; i < u32(m_draws.size()); i++) {
		const DrawCmd & d = m_draws[i];
		if(!d.inHdr || !d.state.getDepthWrite() || d.topology != SDL_GPU_PRIMITIVETYPE_TRIANGLELIST) {
			continue;
		}
		if(d.fsUniforms.stageAlphaOps.w != 1u) {
			continue;
		}
		casters.push_back(i);
	}
	if(casters.empty()) {
		return;
	}
	
	SDL_GPUDepthStencilTargetInfo depthInfo = { };
	depthInfo.texture = m_shadowAtlas;
	depthInfo.clear_depth = 1.f;
	depthInfo.load_op = SDL_GPU_LOADOP_CLEAR;
	depthInfo.store_op = SDL_GPU_STOREOP_STORE;
	depthInfo.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
	depthInfo.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	
	SDL_GPURenderPass * shadowPass = SDL_BeginGPURenderPass(cmdBuf, nullptr, 0, &depthInfo);
	if(!shadowPass) {
		return;
	}
	
	struct FaceBasis {
		glm::vec3 R;
		glm::vec3 U;
		glm::vec3 F;
	};
	static const FaceBasis kFaces[6] = {
		{ {  0.f, 0.f, -1.f }, { 0.f, 1.f,  0.f }, {  1.f,  0.f,  0.f } }, // +X
		{ {  0.f, 0.f,  1.f }, { 0.f, 1.f,  0.f }, { -1.f,  0.f,  0.f } }, // -X
		{ {  1.f, 0.f,  0.f }, { 0.f, 0.f, -1.f }, {  0.f,  1.f,  0.f } }, // +Y
		{ {  1.f, 0.f,  0.f }, { 0.f, 0.f,  1.f }, {  0.f, -1.f,  0.f } }, // -Y
		{ {  1.f, 0.f,  0.f }, { 0.f, 1.f,  0.f }, {  0.f,  0.f,  1.f } }, // +Z
		{ { -1.f, 0.f,  0.f }, { 0.f, 1.f,  0.f }, {  0.f,  0.f, -1.f } }, // -Z
	};
	
	auto makeFaceMatrix = [](const glm::vec3 & pos, float zNear, float zFar, const FaceBasis & b) -> glm::mat4 {
		float Q = zFar / std::max(zFar - zNear, 1.f);
		glm::mat4 m(0.f);
		m[0][0] = b.R.x;      m[1][0] = b.R.y;      m[2][0] = b.R.z;      m[3][0] = -glm::dot(b.R, pos);
		m[0][1] = b.U.x;      m[1][1] = b.U.y;      m[2][1] = b.U.z;      m[3][1] = -glm::dot(b.U, pos);
		m[0][2] = Q * b.F.x;  m[1][2] = Q * b.F.y;  m[2][2] = Q * b.F.z;  m[3][2] = -Q * (glm::dot(b.F, pos) + zNear);
		m[0][3] = b.F.x;      m[1][3] = b.F.y;      m[2][3] = b.F.z;      m[3][3] = -glm::dot(b.F, pos);
		return m;
	};
	
	SDL_GPUGraphicsPipeline * boundPipe = nullptr;
	SDL_GPUTexture * boundShadowTex = nullptr;
	float boundAlphaThresh = -999.f;
	if(m_indexGpuBuf) {
		SDL_GPUBufferBinding ib = { m_indexGpuBuf, 0 };
		SDL_BindGPUIndexBuffer(shadowPass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
	}
	
	std::vector<u32> lightCasters;
	lightCasters.reserve(casters.size());
	
	for(int slot = 0; slot < 4; slot++) {
		if(m_lightUniforms.shadowFarEn[slot].y < 0.5f) {
			continue;
		}
		glm::vec3 lightPos = glm::vec3(m_lightUniforms.shadowPosNear[slot]);
		float zNear = m_lightUniforms.shadowPosNear[slot].w;
		float zFar = m_lightUniforms.shadowFarEn[slot].x;
		float zFar2 = zFar * zFar;
		
		// Per-light sphere vs AABB cull (eliminates ~75% of distant room meshes across all 6 faces)
		lightCasters.clear();
		for(u32 idx : casters) {
			const DrawCmd & d = m_draws[idx];
			if(d.hasWorldBounds) {
				glm::vec3 clamped = glm::clamp(lightPos, d.aabbMin, d.aabbMax);
				glm::vec3 diff = clamped - lightPos;
				if(glm::dot(diff, diff) > zFar2) {
					continue;
				}
			}
			lightCasters.push_back(idx);
		}
		if(lightCasters.empty()) {
			continue;
		}
		
		for(int face = 0; face < 6; face++) {
			int tileX = face * 512;
			int tileY = slot * 512;
			
			SDL_GPUViewport vp = { float(tileX), float(tileY), 512.f, 512.f, 0.f, 1.f };
			SDL_SetGPUViewport(shadowPass, &vp);
			SDL_Rect sc = { tileX, tileY, 512, 512 };
			SDL_SetGPUScissor(shadowPass, &sc);
			
			const FaceBasis & fb = kFaces[face];
			glm::mat4 faceVP = makeFaceMatrix(lightPos, zNear, zFar, fb);
			
			for(u32 idx : lightCasters) {
				const DrawCmd & d = m_draws[idx];
				if(d.hasWorldBounds) {
					// Fast 90-degree cubemap face frustum cull over the 8 AABB corners
					bool anyFront = false, anyNear = false;
					bool allRight = true, allLeft = true, allTop = true, allBottom = true;
					for(int c = 0; c < 8; c++) {
						glm::vec3 pt(
							(c & 1) ? d.aabbMax.x : d.aabbMin.x,
							(c & 2) ? d.aabbMax.y : d.aabbMin.y,
							(c & 4) ? d.aabbMax.z : d.aabbMin.z
						);
						glm::vec3 rel = pt - lightPos;
						float f = glm::dot(rel, fb.F);
						float r = glm::dot(rel, fb.R);
						float u = glm::dot(rel, fb.U);
						if(f >= zNear) anyFront = true;
						if(f <= zFar)  anyNear = true;
						if(r <=  f) allRight = false;
						if(r >= -f) allLeft = false;
						if(u <=  f) allTop = false;
						if(u >= -f) allBottom = false;
					}
					if(!anyFront || !anyNear || allRight || allLeft || allTop || allBottom) {
						continue;
					}
				}
				
				SDL_GPUGraphicsPipeline * pipe = nullptr;
				switch(d.layout) {
					case LayoutSMY:  pipe = m_pipeShadowSMY; break;
					case LayoutSMY3: pipe = m_pipeShadowSMY3; break;
					case LayoutTL:   pipe = m_pipeShadowTL; break;
				}
				if(!pipe) {
					continue;
				}
				if(pipe != boundPipe) {
					SDL_BindGPUGraphicsPipeline(shadowPass, pipe);
					boundPipe = pipe;
					boundShadowTex = nullptr;
					boundAlphaThresh = -999.f;
				}
				
				bool isIntensity0 = (d.fsUniforms.stageColorOps.w & 1u) != 0u;
				float alphaThresh = (!isIntensity0 && d.fsUniforms.fogParams.z >= 0.f && d.textures[0] && d.textures[0]->getHandle())
				                    ? d.fsUniforms.fogParams.z
				                    : -1.f;
				SDL_GPUTexture * shadowTex = (alphaThresh >= 0.f) ? d.textures[0]->getHandle() : m_dummyWhiteTex;
				if(shadowTex != boundShadowTex) {
					SDL_GPUSampler * smp = m_postNearestSampler;
					if(alphaThresh >= 0.f) {
						auto sit = m_samplers.find(d.samplerKeys[0]);
						if(sit != m_samplers.end()) {
							smp = sit->second;
						}
					}
					SDL_GPUTextureSamplerBinding texBind = { shadowTex, smp };
					SDL_BindGPUFragmentSamplers(shadowPass, 0, &texBind, 1);
					boundShadowTex = shadowTex;
				}
				if(alphaThresh != boundAlphaThresh) {
					PostVec4Uniform sfu = { glm::vec4(alphaThresh, 0.f, 0.f, 0.f) };
					SDL_PushGPUFragmentUniformData(cmdBuf, 0, &sfu, sizeof(sfu));
					boundAlphaThresh = alphaThresh;
				}
				
				ShadowVsUniforms su = { };
				su.lightViewProj = faceVP;
				su.invCameraViewProj = d.vsUniforms.invViewProj;
				su.viewportScale = d.vsUniforms.viewportScale;
				SDL_PushGPUVertexUniformData(cmdBuf, 0, &su, sizeof(ShadowVsUniforms));
				
				SDL_GPUBufferBinding vb = { m_vertexGpuBuf, d.vertexByteOffset };
				SDL_BindGPUVertexBuffers(shadowPass, 0, &vb, 1);
				
				if(d.indexed) {
					SDL_DrawGPUIndexedPrimitives(shadowPass, d.indexCount, 1, d.firstIndex, 0, 0);
				} else {
					SDL_DrawGPUPrimitives(shadowPass, d.vertexCount, 1, 0, 0);
				}
			}
		}
	}
	
	SDL_EndGPURenderPass(shadowPass);
}

void SDLGpuRenderer::runPostProcess(SDL_GPUCommandBuffer * cmdBuf, u32 width, u32 height) {
	if(!m_hdrTarget || !m_colorTarget || !m_pipeTonemap) {
		return;
	}
	
	auto runFullscreenPass = [&](SDL_GPUTexture * dstTex, u32 dstW, u32 dstH,
	                             SDL_GPUGraphicsPipeline * pipe,
	                             const SDL_GPUTextureSamplerBinding * bindings, Uint32 numBindings,
	                             const void * uniformData, Uint32 uniformSize) {
		SDL_GPUColorTargetInfo targetInfo = { };
		targetInfo.texture = dstTex;
		targetInfo.load_op = SDL_GPU_LOADOP_DONT_CARE;
		targetInfo.store_op = SDL_GPU_STOREOP_STORE;
		
		SDL_GPURenderPass * postPass = SDL_BeginGPURenderPass(cmdBuf, &targetInfo, 1, nullptr);
		SDL_BindGPUGraphicsPipeline(postPass, pipe);
		SDL_GPUViewport vp = { 0.f, 0.f, float(dstW), float(dstH), 0.f, 1.f };
		SDL_SetGPUViewport(postPass, &vp);
		SDL_Rect sc = { 0, 0, int(dstW), int(dstH) };
		SDL_SetGPUScissor(postPass, &sc);
		SDL_PushGPUFragmentUniformData(cmdBuf, 0, uniformData, uniformSize);
		SDL_BindGPUFragmentSamplers(postPass, 0, bindings, numBindings);
		SDL_DrawGPUPrimitives(postPass, 3, 1, 0, 0);
		SDL_EndGPURenderPass(postPass);
	};
	
	// 1. GTAO / SSAO + separable bilateral blur (half-res)
	SDL_GPUTexture * aoFinalTex = m_dummyWhiteTex;
	if(m_depthSampleable && m_depthTarget && m_aoTarget && m_aoBlurTemp && m_pipeGtao && m_pipeAoBlur) {
		GtaoUniforms gtaoU = { };
		gtaoU.invProj = glm::inverse(m_sceneProjection);
		gtaoU.texelAndParams = glm::vec4(1.f / float(m_halfWidth), 1.f / float(m_halfHeight), 52.f, 0.95f);
		gtaoU.projParams = glm::vec4(m_sceneProjection[0][0], -m_sceneProjection[1][1], 1.5f, 52.f);
		SDL_GPUTextureSamplerBinding gtaoBind[1] = { { m_depthTarget, m_postNearestSampler } };
		runFullscreenPass(m_aoTarget, m_halfWidth, m_halfHeight, m_pipeGtao, gtaoBind, 1, &gtaoU, sizeof(gtaoU));
		
		PostVec4Uniform blurH = { glm::vec4(1.f / float(m_halfWidth), 0.f, 450.f, 0.f) };
		SDL_GPUTextureSamplerBinding blurHBind[2] = {
			{ m_aoTarget, m_postLinearSampler },
			{ m_depthTarget, m_postNearestSampler }
		};
		runFullscreenPass(m_aoBlurTemp, m_halfWidth, m_halfHeight, m_pipeAoBlur, blurHBind, 2, &blurH, sizeof(blurH));
		
		PostVec4Uniform blurV = { glm::vec4(0.f, 1.f / float(m_halfHeight), 450.f, 0.f) };
		SDL_GPUTextureSamplerBinding blurVBind[2] = {
			{ m_aoBlurTemp, m_postLinearSampler },
			{ m_depthTarget, m_postNearestSampler }
		};
		runFullscreenPass(m_aoTarget, m_halfWidth, m_halfHeight, m_pipeAoBlur, blurVBind, 2, &blurV, sizeof(blurV));
		aoFinalTex = m_aoTarget;
	}
	
	// 2. Shadow-Aware Volumetric Fog & Torchlight God-Rays (quarter-res raymarch + bilateral depth upsample to half-res)
	SDL_GPUTexture * volFinalTex = m_dummyWhiteTex;
	float volStrength = 0.f;
	if(m_depthSampleable && m_depthTarget && m_volTarget && m_volBlurTemp && m_volUpscaled && m_pipeVolumetric && m_pipeVolBlur) {
		Color4f fogCf(m_fogColor);
		VolumetricUniforms volU = { };
		volU.invViewProj = glm::inverse(m_sceneProjection * m_sceneView);
		volU.cameraPosAndCount = m_lightUniforms.cameraPosAndCount;
		volU.volParams = glm::vec4(0.42f, 0.000035f, 0.45f, 520.f);
		for(int s = 0; s < 4; s++) {
			volU.shadowPosNear[s] = m_lightUniforms.shadowPosNear[s];
			volU.shadowFarEn[s] = m_lightUniforms.shadowFarEn[s];
		}
		volU.screenAndAmbient = glm::vec4(float(m_quarterWidth), float(m_quarterHeight),
		                                  0.f, m_sceneHadFog ? 0.14f : 0.f);
		volU.levelFogColor = glm::vec4(srgbChannelToLinear(fogCf.r),
		                               srgbChannelToLinear(fogCf.g),
		                               srgbChannelToLinear(fogCf.b), 0.f);
		std::memcpy(volU.lights, m_lightUniforms.lights, sizeof(volU.lights));
		
		SDL_GPUTexture * shadowTex = m_shadowAtlas ? m_shadowAtlas : m_dummyWhiteTex;
		SDL_GPUTextureSamplerBinding volBind[2] = {
			{ m_depthTarget, m_postNearestSampler },
			{ shadowTex, m_postNearestSampler }
		};
		runFullscreenPass(m_volTarget, m_quarterWidth, m_quarterHeight, m_pipeVolumetric, volBind, 2, &volU, sizeof(volU));
		
		PostVec4Uniform vBlurH = { glm::vec4(1.f / float(m_quarterWidth), 0.f, 400.f, 0.f) };
		SDL_GPUTextureSamplerBinding vBlurHBind[2] = {
			{ m_volTarget, m_postLinearSampler },
			{ m_depthTarget, m_postNearestSampler }
		};
		runFullscreenPass(m_volBlurTemp, m_quarterWidth, m_quarterHeight, m_pipeVolBlur, vBlurHBind, 2, &vBlurH, sizeof(vBlurH));
		
		PostVec4Uniform vBlurV = { glm::vec4(0.f, 1.f / float(m_quarterHeight), 440.f, 0.f) };
		SDL_GPUTextureSamplerBinding vBlurVBind[2] = {
			{ m_volBlurTemp, m_postLinearSampler },
			{ m_depthTarget, m_postNearestSampler }
		};
		runFullscreenPass(m_volUpscaled, m_halfWidth, m_halfHeight, m_pipeVolBlur, vBlurVBind, 2, &vBlurV, sizeof(vBlurV));
		
		volFinalTex = m_volUpscaled;
		volStrength = 1.0f;
	}
	
	// 3. Dual-scale HDR Bloom (strictly > 1.35 HDR fire, lava, magic & specular glints — never smearing stone walls)
	SDL_GPUTexture * bloomNearTex = m_dummyWhiteTex;
	SDL_GPUTexture * bloomWideTex = m_dummyWhiteTex;
	float bloomStrength = 0.f;
	if(m_bloomNearA && m_bloomNearB && m_bloomWideA && m_bloomWideB && m_pipeBloomPrefilter && m_pipeBloomBlur) {
		PostVec4Uniform preU = { glm::vec4(1.f / float(width), 1.f / float(height), 1.35f, 0.24f) };
		SDL_GPUTextureSamplerBinding preBind[1] = { { m_hdrTarget, m_postLinearSampler } };
		runFullscreenPass(m_bloomNearA, m_halfWidth, m_halfHeight, m_pipeBloomPrefilter, preBind, 1, &preU, sizeof(preU));
		
		// Tight bloom blur (half-res)
		PostVec4Uniform nearH = { glm::vec4(1.25f / float(m_halfWidth), 0.f, 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding nearHBind[1] = { { m_bloomNearA, m_postLinearSampler } };
		runFullscreenPass(m_bloomNearB, m_halfWidth, m_halfHeight, m_pipeBloomBlur, nearHBind, 1, &nearH, sizeof(nearH));
		
		PostVec4Uniform nearV = { glm::vec4(0.f, 1.25f / float(m_halfHeight), 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding nearVBind[1] = { { m_bloomNearB, m_postLinearSampler } };
		runFullscreenPass(m_bloomNearA, m_halfWidth, m_halfHeight, m_pipeBloomBlur, nearVBind, 1, &nearV, sizeof(nearV));
		
		// Wide atmospheric firelight halo (quarter-res, 2 passes)
		PostVec4Uniform wideH = { glm::vec4(1.6f / float(m_quarterWidth), 0.f, 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding wideHBind[1] = { { m_bloomNearA, m_postLinearSampler } };
		runFullscreenPass(m_bloomWideB, m_quarterWidth, m_quarterHeight, m_pipeBloomBlur, wideHBind, 1, &wideH, sizeof(wideH));
		
		PostVec4Uniform wideV = { glm::vec4(0.f, 1.6f / float(m_quarterHeight), 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding wideVBind[1] = { { m_bloomWideB, m_postLinearSampler } };
		runFullscreenPass(m_bloomWideA, m_quarterWidth, m_quarterHeight, m_pipeBloomBlur, wideVBind, 1, &wideV, sizeof(wideV));
		
		// Second wide pass for silky wide torch glow
		PostVec4Uniform wideH2 = { glm::vec4(2.2f / float(m_quarterWidth), 0.f, 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding wideH2Bind[1] = { { m_bloomWideA, m_postLinearSampler } };
		runFullscreenPass(m_bloomWideB, m_quarterWidth, m_quarterHeight, m_pipeBloomBlur, wideH2Bind, 1, &wideH2, sizeof(wideH2));
		
		PostVec4Uniform wideV2 = { glm::vec4(0.f, 2.2f / float(m_quarterHeight), 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding wideV2Bind[1] = { { m_bloomWideB, m_postLinearSampler } };
		runFullscreenPass(m_bloomWideA, m_quarterWidth, m_quarterHeight, m_pipeBloomBlur, wideV2Bind, 1, &wideV2, sizeof(wideV2));
		
		bloomNearTex = m_bloomNearA;
		bloomWideTex = m_bloomWideA;
		bloomStrength = 0.22f;
	}
	
	// 4. Final Hybrid Filmic (PBR Neutral + ACES Fitted) Composite -> m_colorTarget (ready for crisp 2D HUD overlay)
	TonemapUniforms tmU = { };
	tmU.params = glm::vec4(1.04f, bloomStrength, (aoFinalTex != m_dummyWhiteTex) ? 0.38f : 0.f, m_gamma);
	tmU.screenSize = glm::vec4(float(width), float(height), 1.f, volStrength);
	SDL_GPUTextureSamplerBinding tmBind[5] = {
		{ m_hdrTarget, m_postLinearSampler },
		{ aoFinalTex, m_postLinearSampler },
		{ bloomNearTex, m_postLinearSampler },
		{ bloomWideTex, m_postLinearSampler },
		{ volFinalTex, m_postLinearSampler }
	};
	runFullscreenPass(m_colorTarget, width, height, m_pipeTonemap, tmBind, 5, &tmU, sizeof(tmU));
}

void SDLGpuRenderer::flushFrameToOffscreen(SDL_GPUCommandBuffer * cmdBuf, u32 width, u32 height) {
	ensureRenderTargets(width, height);
	if(!m_colorTarget || !m_depthTarget) {
		resetFrameState();
		return;
	}
	
	// 1. Copy pass: upload all pending textures + frame vertex/index buffers
	flushPendingTextureUploads(cmdBuf);
	gatherSceneLights();
	
	u32 vBytes = u32(m_frameVertexData.size());
	u32 iBytes = u32(m_frameIndexData.size() * sizeof(u32));
	if(vBytes > 0 || iBytes > 0) {
		ensureGpuBuffers(vBytes, iBytes);
		if(vBytes > 0) {
			void * dst = SDL_MapGPUTransferBuffer(m_device, m_vertexTransferBuf, true);
			std::memcpy(dst, m_frameVertexData.data(), vBytes);
			SDL_UnmapGPUTransferBuffer(m_device, m_vertexTransferBuf);
		}
		if(iBytes > 0) {
			void * dst = SDL_MapGPUTransferBuffer(m_device, m_indexTransferBuf, true);
			std::memcpy(dst, m_frameIndexData.data(), iBytes);
			SDL_UnmapGPUTransferBuffer(m_device, m_indexTransferBuf);
		}
		
		SDL_GPUCopyPass * copyPass = SDL_BeginGPUCopyPass(cmdBuf);
		if(vBytes > 0) {
			SDL_GPUTransferBufferLocation src = { m_vertexTransferBuf, 0 };
			SDL_GPUBufferRegion dst = { m_vertexGpuBuf, 0, vBytes };
			SDL_UploadToGPUBuffer(copyPass, &src, &dst, true);
		}
		if(iBytes > 0) {
			SDL_GPUTransferBufferLocation src = { m_indexTransferBuf, 0 };
			SDL_GPUBufferRegion dst = { m_indexGpuBuf, 0, iBytes };
			SDL_UploadToGPUBuffer(copyPass, &src, &dst, true);
		}
		SDL_EndGPUCopyPass(copyPass);
	}
	
	// 1b. Render omnidirectional 6-face shadow atlas for the 2 nearest hero lights before main 3D pass
	renderShadowAtlas(cmdBuf);
	
	// 2. Render passes: replay recorded Clears, Draws, and PostProcess boundary
	SDL_GPURenderPass * pass = nullptr;
	bool passIsHdr = false;
	bool colorInitialized = m_hasRenderedOffscreen;
	bool hdrInitialized = false;
	bool depthInitialized = m_hasRenderedOffscreen;
	
	auto beginPass = [&](bool targetHdr, bool clearC, SDL_FColor cc, bool clearD, float cd) {
		if(pass) {
			SDL_EndGPURenderPass(pass);
			pass = nullptr;
		}
		bool useHdr = targetHdr && (m_hdrTarget != nullptr);
		SDL_GPUTexture * activeColor = useHdr ? m_hdrTarget : m_colorTarget;
		bool & activeInit = useHdr ? hdrInitialized : colorInitialized;
		
		SDL_GPUColorTargetInfo colorInfo = { };
		colorInfo.texture = activeColor;
		colorInfo.clear_color = cc;
		colorInfo.load_op = clearC
		                    ? SDL_GPU_LOADOP_CLEAR
		                    : (activeInit ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR);
		colorInfo.store_op = SDL_GPU_STOREOP_STORE;
		
		SDL_GPUDepthStencilTargetInfo depthInfo = { };
		depthInfo.texture = m_depthTarget;
		depthInfo.clear_depth = cd;
		depthInfo.load_op = clearD
		                    ? SDL_GPU_LOADOP_CLEAR
		                    : (depthInitialized ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR);
		depthInfo.store_op = SDL_GPU_STOREOP_STORE;
		depthInfo.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depthInfo.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		
		pass = SDL_BeginGPURenderPass(cmdBuf, &colorInfo, 1, &depthInfo);
		passIsHdr = useHdr;
		activeInit = true;
		depthInitialized = true;
		if(pass) {
			SDL_PushGPUFragmentUniformData(cmdBuf, 1, &m_lightUniforms, sizeof(LightUniforms));
			if(m_indexGpuBuf) {
				SDL_GPUBufferBinding ib = { m_indexGpuBuf, 0 };
				SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
			}
		}
	};
	
	SDL_GPUGraphicsPipeline * boundPipeline = nullptr;
	
	for(size_t ci = 0; ci < m_commands.size(); ci++) {
		const FrameCommand & fc = m_commands[ci];
		if(fc.type == FrameCommand::CmdEnd3DScene) {
			if(pass) {
				SDL_EndGPURenderPass(pass);
				pass = nullptr;
				boundPipeline = nullptr;
			}
			runPostProcess(cmdBuf, width, height);
			colorInitialized = true;
			continue;
		}
		if(fc.type == FrameCommand::CmdClear) {
			ClearCmd c = m_clears[fc.index];
			while(ci + 1 < m_commands.size() && m_commands[ci + 1].type == FrameCommand::CmdClear
			      && m_clears[m_commands[ci + 1].index].inHdr == c.inHdr) {
				const ClearCmd & next = m_clears[m_commands[ci + 1].index];
				if(next.clearColor) {
					c.clearColor = true;
					c.color = next.color;
				}
				if(next.clearDepth) {
					c.clearDepth = true;
					c.depth = next.depth;
				}
				ci++;
			}
			beginPass(c.inHdr, c.clearColor, c.color, c.clearDepth, c.depth);
			boundPipeline = nullptr;
		} else {
			const DrawCmd & d = m_draws[fc.index];
			bool wantHdr = d.inHdr && (m_hdrTarget != nullptr);
			if(!pass || passIsHdr != wantHdr) {
				beginPass(wantHdr, false, SDL_FColor{ 0.f, 0.f, 0.f, 1.f }, false, 1.f);
				boundPipeline = nullptr;
			}
			SDL_GPUGraphicsPipeline * pipe = getOrCreatePipeline(d.layout, d.topology, d.fillMode, d.state, wantHdr);
			if(!pipe) {
				continue;
			}
			if(pipe != boundPipeline) {
				SDL_BindGPUGraphicsPipeline(pass, pipe);
				boundPipeline = pipe;
			}
			
			SDL_GPUViewport vp = {
				float(d.viewport.left),
				float(d.viewport.top),
				float(std::max<int>(1, int(d.viewport.width()))),
				float(std::max<int>(1, int(d.viewport.height()))),
				0.f,
				1.f
			};
			SDL_SetGPUViewport(pass, &vp);
			
			SDL_Rect sc;
			if(d.scissor.isValid()) {
				sc.x = std::max<int>(0, int(d.scissor.left));
				sc.y = std::max<int>(0, int(d.scissor.top));
				sc.w = std::max<int>(0, std::min<int>(int(width) - sc.x, int(d.scissor.width())));
				sc.h = std::max<int>(0, std::min<int>(int(height) - sc.y, int(d.scissor.height())));
			} else {
				sc = { 0, 0, int(width), int(height) };
			}
			SDL_SetGPUScissor(pass, &sc);
			
			SDL_PushGPUVertexUniformData(cmdBuf, 0, &d.vsUniforms, sizeof(VsUniforms));
			SDL_PushGPUFragmentUniformData(cmdBuf, 0, &d.fsUniforms, sizeof(FsUniforms));
			
			SDL_GPUTextureSamplerBinding bindings[6];
			SDL_GPUSampler * smp0 = nullptr;
			for(int s = 0; s < 3; s++) {
				SDL_GPUTexture * texHandle = (d.textures[s] && d.textures[s]->getHandle())
				                             ? d.textures[s]->getHandle()
				                             : m_dummyWhiteTex;
				auto sit = m_samplers.find(d.samplerKeys[s]);
				SDL_GPUSampler * smp = (sit != m_samplers.end())
				                       ? sit->second
				                       : getOrCreateSampler(0, TextureStage::WrapRepeat,
				                                            TextureStage::FilterLinear,
				                                            TextureStage::FilterLinear, false, 0.f);
				if(s == 0) {
					smp0 = smp;
				}
				bindings[s] = { texHandle, smp };
			}
			auto pbrIt = m_samplers.find(d.pbrSamplerKey);
			SDL_GPUSampler * pbrSmp = (pbrIt != m_samplers.end()) ? pbrIt->second : smp0;
			SDL_GPUTexture * normalHandle = (d.textures[0] && d.textures[0]->getNormalHandle())
			                                ? d.textures[0]->getNormalHandle()
			                                : m_dummyFlatNormalTex;
			SDL_GPUTexture * ormHandle = (d.textures[0] && d.textures[0]->getOrmHandle())
			                             ? d.textures[0]->getOrmHandle()
			                             : m_dummyDefaultOrmTex;
			SDL_GPUTexture * shadowHandle = m_shadowAtlas ? m_shadowAtlas : m_dummyWhiteTex;
			bindings[3] = { normalHandle, pbrSmp };
			bindings[4] = { ormHandle, pbrSmp };
			bindings[5] = { shadowHandle, m_postNearestSampler };
			SDL_BindGPUFragmentSamplers(pass, 0, bindings, 6);
			
			SDL_GPUBufferBinding vb = { m_vertexGpuBuf, d.vertexByteOffset };
			SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
			
			if(d.indexed) {
				SDL_DrawGPUIndexedPrimitives(pass, d.indexCount, 1, d.firstIndex, 0, 0);
			} else {
				SDL_DrawGPUPrimitives(pass, d.vertexCount, 1, 0, 0);
			}
		}
	}
	
	if(!pass && !m_hasRenderedOffscreen) {
		beginPass(false, true, SDL_FColor{ 0.f, 0.f, 0.f, 1.f }, true, 1.f);
	}
	if(pass) {
		SDL_EndGPURenderPass(pass);
	}
	
	m_hasRenderedOffscreen = true;
	resetFrameState();
}

void SDLGpuRenderer::resetFrameState() {
	m_frameVertexData.clear();
	m_frameIndexData.clear();
	m_clears.clear();
	m_draws.clear();
	m_commands.clear();
	m_sceneHadFog = false;
}

void SDLGpuRenderer::present() {
	ARX_PROFILE_FUNC();
	if(!m_device || !m_window) {
		return;
	}
	
	SDL_GPUCommandBuffer * cmdBuf = SDL_AcquireGPUCommandBuffer(m_device);
	if(!cmdBuf) {
		LogError << "SDL_AcquireGPUCommandBuffer failed: " << SDL_GetError();
		resetFrameState();
		return;
	}
	
	SDL_GPUTexture * swapchainTex = nullptr;
	Uint32 swapW = 0, swapH = 0;
	if(!SDL_WaitAndAcquireGPUSwapchainTexture(cmdBuf, m_window, &swapchainTex, &swapW, &swapH)) {
		LogError << "SDL_WaitAndAcquireGPUSwapchainTexture failed: " << SDL_GetError();
		SDL_CancelGPUCommandBuffer(cmdBuf);
		resetFrameState();
		return;
	}
	
	if(!swapchainTex || swapW == 0 || swapH == 0) {
		// Window minimized or occluded — still flush pending texture uploads if any
		flushPendingTextureUploads(cmdBuf);
		SDL_SubmitGPUCommandBuffer(cmdBuf);
		resetFrameState();
		return;
	}
	
	flushFrameToOffscreen(cmdBuf, swapW, swapH);
	
	if(m_colorTarget) {
		SDL_GPUBlitInfo blit = { };
		blit.source.texture = m_colorTarget;
		blit.source.w = m_targetWidth;
		blit.source.h = m_targetHeight;
		blit.destination.texture = swapchainTex;
		blit.destination.w = swapW;
		blit.destination.h = swapH;
		blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
		blit.filter = SDL_GPU_FILTER_LINEAR;
		SDL_BlitGPUTexture(cmdBuf, &blit);
	}
	
	SDL_SubmitGPUCommandBuffer(cmdBuf);
}

bool SDLGpuRenderer::setVSync(int vsync) {
	if(!m_device || !m_windowClaimed) {
		return true;
	}
	SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
	if(vsync == 0) {
		if(SDL_WindowSupportsGPUPresentMode(m_device, m_window, SDL_GPU_PRESENTMODE_IMMEDIATE)) {
			mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
		} else if(SDL_WindowSupportsGPUPresentMode(m_device, m_window, SDL_GPU_PRESENTMODE_MAILBOX)) {
			mode = SDL_GPU_PRESENTMODE_MAILBOX;
		}
	} else if(vsync < 0) {
		if(SDL_WindowSupportsGPUPresentMode(m_device, m_window, SDL_GPU_PRESENTMODE_MAILBOX)) {
			mode = SDL_GPU_PRESENTMODE_MAILBOX;
		}
	}
	if(SDL_SetGPUSwapchainParameters(m_device, m_window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode)) {
		m_presentMode = mode;
		return true;
	}
	return false;
}

bool SDLGpuRenderer::getSnapshot(Image & image) {
	if(!m_device) {
		return false;
	}
	int pw = 0, ph = 0;
	SDL_GetWindowSizeInPixels(m_window, &pw, &ph);
	if(pw <= 0 || ph <= 0) {
		return false;
	}
	
	SDL_GPUCommandBuffer * cmdBuf = SDL_AcquireGPUCommandBuffer(m_device);
	if(!cmdBuf) {
		return false;
	}
	
	if(!m_commands.empty() || !m_colorTarget) {
		flushFrameToOffscreen(cmdBuf, u32(pw), u32(ph));
	}
	if(!m_colorTarget) {
		SDL_CancelGPUCommandBuffer(cmdBuf);
		return false;
	}
	
	const u32 w = m_targetWidth;
	const u32 h = m_targetHeight;
	const u32 byteSize = w * h * 4;
	
	SDL_GPUTransferBufferCreateInfo tbInfo = { };
	tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	tbInfo.size = byteSize;
	SDL_GPUTransferBuffer * tb = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
	if(!tb) {
		SDL_CancelGPUCommandBuffer(cmdBuf);
		return false;
	}
	
	SDL_GPUCopyPass * copyPass = SDL_BeginGPUCopyPass(cmdBuf);
	SDL_GPUTextureRegion src = { };
	src.texture = m_colorTarget;
	src.w = w;
	src.h = h;
	src.d = 1;
	SDL_GPUTextureTransferInfo dst = { };
	dst.transfer_buffer = tb;
	dst.offset = 0;
	SDL_DownloadFromGPUTexture(copyPass, &src, &dst);
	SDL_EndGPUCopyPass(copyPass);
	
	SDL_GPUFence * fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmdBuf);
	if(fence) {
		SDL_WaitForGPUFences(m_device, true, &fence, 1);
		SDL_ReleaseGPUFence(m_device, fence);
	}
	
	const u8 * mapped = static_cast<const u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, false));
	if(!mapped) {
		SDL_ReleaseGPUTransferBuffer(m_device, tb);
		return false;
	}
	
	image.create(w, h, Image::Format_R8G8B8);
	u8 * out = image.getData();
	const size_t pixels = size_t(w) * size_t(h);
	for(size_t i = 0; i < pixels; i++) {
		out[i * 3 + 0] = mapped[i * 4 + 0];
		out[i * 3 + 1] = mapped[i * 4 + 1];
		out[i * 3 + 2] = mapped[i * 4 + 2];
	}
	
	SDL_UnmapGPUTransferBuffer(m_device, tb);
	SDL_ReleaseGPUTransferBuffer(m_device, tb);
	return true;
}

bool SDLGpuRenderer::getSnapshot(Image & image, size_t width, size_t height) {
	Image fullsize;
	if(!getSnapshot(fullsize)) {
		return false;
	}
	image.resizeFrom(fullsize, width, height);
	return true;
}
