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
#include "graphics/data/GlbMesh.h"
#include "graphics/sdlgpu/SDLGpuShaders.h"
#include "gui/Credits.h"
#include "io/fs/FileStream.h"
#include "io/fs/Filesystem.h"
#include "io/log/Logger.h"
#include "io/resource/PakReader.h"
#include "platform/CrashHandler.h"
#include "graphics/sdlgpu/ProceduralPbr.h"
#include "platform/ProgramOptions.h"
#include "platform/profiler/Profiler.h"
#include "scene/Light.h"
#include "window/RenderWindow.h"

static bool g_disablePostProcess = false;
static bool g_disableProceduralPbr = false;
static bool g_logLoadedTextures = false;
static int g_cliRemasterQuality = -1;
static int g_cliRenderScale = -1;

static void disablePostProcessOption() {
	g_disablePostProcess = true;
}

static void disableProceduralPbrOption() {
	g_disableProceduralPbr = true;
}

static void logTexturesOption() {
	g_logLoadedTextures = true;
}

static void setRemasterQualityOption(int q) {
	g_cliRemasterQuality = std::clamp(q, 0, 2);
}

static void setRenderScaleOption(int pct) {
	g_cliRenderScale = (pct <= 0) ? 0 : std::clamp(pct, 50, 100);
}

ARX_PROGRAM_OPTION("no-postprocess", "", "Disable HDR/ACES/Bloom/GTAO/PBR post-processing", &disablePostProcessOption)
ARX_PROGRAM_OPTION("no-procedural-pbr", "", "Disable on-the-fly procedural PBR maps for vanilla .pak textures", &disableProceduralPbrOption)
ARX_PROGRAM_OPTION("log-textures", "", "Log 3D textures loaded by SDLGpuRenderer", &logTexturesOption)
ARX_PROGRAM_OPTION_ARG("remaster-quality", "", "Override remaster quality preset (0=Eco, 1=Cool Laptop, 2=Ultra)", &setRemasterQualityOption, "PRESET")
ARX_PROGRAM_OPTION_ARG("render-scale", "", "Override 3D internal render scale percentage (0=Auto, 50..100)", &setRenderScaleOption, "PERCENT")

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

struct DdsHeaderParsed {
	u32 width = 0;
	u32 height = 0;
	u32 mipCount = 1;
	u32 blockBytes = 0;
	u32 miscFlags2 = 0;
	SDL_GPUTextureFormat gpuFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
	bool isBc5 = false;
	bool alphaOpaque = false;
};

u32 readLe32(const u8 * p) {
	return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24);
}

u32 readBe32(const u8 * p) {
	return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
}

bool parseDdsDx10HeaderBytes(const u8 * hdr, size_t len, bool wantSrgb, DdsHeaderParsed & out) {
	if(len < 148) {
		return false;
	}
	if(readLe32(hdr + 0) != 0x20534444u || readLe32(hdr + 4) != 124u) {
		return false;
	}
	const u32 h = readLe32(hdr + 12);
	const u32 w = readLe32(hdr + 16);
	const u32 mips = std::max<u32>(1u, readLe32(hdr + 28));
	const u32 pfFlags = readLe32(hdr + 80);
	const u32 fourCC = readLe32(hdr + 84);
	if(w == 0 || h == 0 || (pfFlags & 0x4u) == 0 || fourCC != 0x30315844u) {
		return false;
	}
	const u32 dxgiFmt = readLe32(hdr + 128);
	const u32 miscFlags2 = readLe32(hdr + 144);
	out = { };
	out.width = w;
	out.height = h;
	out.mipCount = mips;
	out.miscFlags2 = miscFlags2;
	out.alphaOpaque = (miscFlags2 == 3u); // DDS_ALPHA_MODE_OPAQUE
	switch(dxgiFmt) {
		case 71u: // DXGI_FORMAT_BC1_UNORM
		case 72u: // DXGI_FORMAT_BC1_UNORM_SRGB
			out.blockBytes = 8u;
			out.gpuFormat = wantSrgb ? SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM_SRGB : SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM;
			return true;
		case 77u: // DXGI_FORMAT_BC3_UNORM
		case 78u: // DXGI_FORMAT_BC3_UNORM_SRGB
			out.blockBytes = 16u;
			out.gpuFormat = wantSrgb ? SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM_SRGB : SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM;
			return true;
		case 80u: // DXGI_FORMAT_BC4_UNORM
			out.blockBytes = 8u;
			out.gpuFormat = SDL_GPU_TEXTUREFORMAT_BC4_R_UNORM;
			return true;
		case 83u: // DXGI_FORMAT_BC5_UNORM
			out.blockBytes = 16u;
			out.gpuFormat = SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM;
			out.isBc5 = true;
			return true;
		case 98u: // DXGI_FORMAT_BC7_UNORM
		case 99u: // DXGI_FORMAT_BC7_UNORM_SRGB
			out.blockBytes = 16u;
			out.gpuFormat = wantSrgb ? SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB : SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM;
			return true;
		default:
			return false;
	}
}

bool inspectDdsFileHeader(const fs::path & diskPath, bool wantSrgb, DdsHeaderParsed & out) {
	fs::ifstream ifs(diskPath, fs::fstream::in | fs::fstream::binary);
	if(!ifs.is_open()) {
		return false;
	}
	u8 hdr[148];
	const size_t n = size_t(fs::read(ifs, hdr, sizeof(hdr)).gcount());
	return parseDdsDx10HeaderBytes(hdr, n, wantSrgb, out);
}

bool inspectPngOrImageHeader(const fs::path & diskPath, u32 & outW, u32 & outH, bool * outOpaque = nullptr) {
	if(outOpaque) {
		*outOpaque = false;
	}
	fs::ifstream ifs(diskPath, fs::fstream::in | fs::fstream::binary);
	if(!ifs.is_open()) {
		return false;
	}
	u8 hdr[32];
	const size_t n = size_t(fs::read(ifs, hdr, sizeof(hdr)).gcount());
	static const u8 kPngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
	if(n >= 26 && std::memcmp(hdr, kPngSig, 8) == 0 && std::memcmp(hdr + 12, "IHDR", 4) == 0) {
		outW = readBe32(hdr + 16);
		outH = readBe32(hdr + 20);
		if(outOpaque) {
			const u8 colorType = hdr[25];
			*outOpaque = (colorType == 2u || colorType == 0u);
		}
		return outW > 0 && outH > 0;
	}
	return false;
}

void loadDdsPlaneFromDisk(const fs::path & diskPath, u32 wantedMips, GpuPreparedPlane & outPlane) {
	outPlane = { };
	fs::ifstream ifs(diskPath, fs::fstream::in | fs::fstream::binary);
	if(!ifs.is_open()) {
		return;
	}
	u8 hdr[148];
	if(size_t(fs::read(ifs, hdr, sizeof(hdr)).gcount()) < 148) {
		return;
	}
	DdsHeaderParsed parsed;
	if(!parseDdsDx10HeaderBytes(hdr, sizeof(hdr), false, parsed)) {
		return;
	}
	const u32 mips = std::min<u32>(std::max<u32>(1u, wantedMips), parsed.mipCount);
	outPlane.mips.reserve(mips);
	u32 totalBytes = 0;
	u32 mw = parsed.width;
	u32 mh = parsed.height;
	for(u32 m = 0; m < mips; m++) {
		const u32 bw = std::max<u32>(1u, (mw + 3u) / 4u);
		const u32 bh = std::max<u32>(1u, (mh + 3u) / 4u);
		const u32 mipBytes = bw * bh * parsed.blockBytes;
		outPlane.mips.push_back({ mw, mh, totalBytes, mipBytes });
		totalBytes += mipBytes;
		mw = std::max<u32>(1u, mw >> 1u);
		mh = std::max<u32>(1u, mh >> 1u);
	}
	outPlane.bytes.resize(totalBytes);
	const size_t got = size_t(fs::read(ifs, outPlane.bytes.data(), totalBytes).gcount());
	if(got != totalBytes) {
		outPlane = { };
		return;
	}
	outPlane.targetW = parsed.width;
	outPlane.targetH = parsed.height;
	outPlane.prebakedMips = true;
	outPlane.valid = true;
}

void loadPngPlaneFromDisk(const fs::path & diskPath, u32 dstW, u32 dstH, bool intensity, GpuPreparedPlane & outPlane) {
	outPlane = { };
	std::string raw = fs::read(diskPath);
	if(raw.empty()) {
		return;
	}
	Image img;
	if(!img.load(raw.data(), raw.size(), diskPath.string().c_str()) || !img.isValid()) {
		return;
	}
	raw.clear();
	raw.shrink_to_fit();
	if(intensity) {
		img.toGrayscale();
	}
	const u32 srcW = u32(img.getWidth());
	const u32 srcH = u32(img.getHeight());
	if(srcW == 0 || srcH == 0) {
		return;
	}
	std::vector<u8> fullRgba;
	convertImageToRgba8(img, fullRgba);
	img.reset();
	
	if(dstW == 0 || dstH == 0 || (dstW == srcW && dstH == srcH)) {
		outPlane.bytes = std::move(fullRgba);
		outPlane.targetW = srcW;
		outPlane.targetH = srcH;
		outPlane.prebakedMips = false;
		outPlane.valid = true;
		return;
	}
	
	// Fast area box-downsample for oversized unbaked _normal.png / _orm.png sidecars
	outPlane.bytes.resize(size_t(dstW) * size_t(dstH) * 4u);
	u8 * dst = outPlane.bytes.data();
	for(u32 y = 0; y < dstH; y++) {
		const u32 sy0 = (y * srcH) / dstH;
		const u32 sy1 = std::max(sy0 + 1u, ((y + 1u) * srcH) / dstH);
		for(u32 x = 0; x < dstW; x++) {
			const u32 sx0 = (x * srcW) / dstW;
			const u32 sx1 = std::max(sx0 + 1u, ((x + 1u) * srcW) / dstW);
			u32 acc[4] = { 0, 0, 0, 0 };
			u32 cnt = 0;
			for(u32 sy = sy0; sy < sy1; sy++) {
				const u8 * row = fullRgba.data() + (size_t(sy) * size_t(srcW) + size_t(sx0)) * 4u;
				for(u32 sx = sx0; sx < sx1; sx++) {
					acc[0] += row[0];
					acc[1] += row[1];
					acc[2] += row[2];
					acc[3] += row[3];
					row += 4;
					cnt++;
				}
			}
			u8 * outPx = dst + (size_t(y) * size_t(dstW) + size_t(x)) * 4u;
			const u32 half = cnt >> 1u;
			outPx[0] = u8((acc[0] + half) / cnt);
			outPx[1] = u8((acc[1] + half) / cnt);
			outPx[2] = u8((acc[2] + half) / cnt);
			outPx[3] = u8((acc[3] + half) / cnt);
		}
	}
	outPlane.targetW = dstW;
	outPlane.targetH = dstH;
	outPlane.prebakedMips = false;
	outPlane.valid = true;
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
	
	~SDLGpuVertexBuffer() override {
		if(m_persistentBuf && m_renderer) {
			m_renderer->releasePersistentBuffer(m_persistentBuf);
			m_persistentBuf = nullptr;
		}
	}
	
	void setData(const Vertex * vertices, size_t count, size_t offset = 0, BufferFlags flags = 0) override {
		ARX_UNUSED(flags);
		arx_assert(offset + count <= m_vertices.size());
		if(count > 0) {
			std::memcpy(m_vertices.data() + offset, vertices, count * sizeof(Vertex));
			m_dirty = true;
			m_aabbCache.clear();
		}
	}
	
	Vertex * lock(BufferFlags flags = 0, size_t offset = 0, size_t count = size_t(-1)) override {
		ARX_UNUSED(flags);
		ARX_UNUSED(count);
		arx_assert(offset <= m_vertices.size());
		m_dirty = true;
		m_aabbCache.clear();
		return m_vertices.data() + offset;
	}
	
	void unlock() override { }
	
	void draw(Renderer::Primitive primitive, size_t count, size_t offset = 0) const override {
		if(count == 0) {
			return;
		}
		arx_assert(offset + count <= m_vertices.size());
		if constexpr(std::is_same_v<Vertex, SMY_VERTEX>) {
			if(ensurePersistentUploaded()) {
				glm::vec3 bmin(0.f), bmax(0.f);
				bool hasBounds = getCachedBounds(offset, count, bmin, bmax);
				m_renderer->recordDrawPersistent(SDLGpuRenderer::LayoutSMY, primitive, m_persistentBuf,
				                                 u32(offset * sizeof(Vertex)), count,
				                                 nullptr, 0, hasBounds, bmin, bmax);
				return;
			}
		}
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
		if constexpr(std::is_same_v<Vertex, SMY_VERTEX>) {
			if(ensurePersistentUploaded()) {
				glm::vec3 bmin(0.f), bmax(0.f);
				bool hasBounds = getCachedBounds(offset, count, bmin, bmax);
				m_renderer->recordDrawPersistent(SDLGpuRenderer::LayoutSMY, primitive, m_persistentBuf,
				                                 u32(offset * sizeof(Vertex)), count,
				                                 indices, nbindices, hasBounds, bmin, bmax);
				return;
			}
		}
		m_renderer->recordDraw(layoutForVertex<Vertex>(), primitive,
		                       m_vertices.data() + offset, sizeof(Vertex), count,
		                       indices, nbindices);
	}
	
private:
	
	bool ensurePersistentUploaded() const {
		if(!m_renderer || m_vertices.empty()) {
			return false;
		}
		if(m_dirty || !m_persistentBuf) {
			const u32 bytes = u32(m_vertices.size() * sizeof(Vertex));
			m_persistentBuf = m_renderer->createOrUpdateStaticVertexBuffer(m_persistentBuf, m_persistentCap,
			                                                               m_vertices.data(), bytes);
			if(!m_persistentBuf) {
				return false;
			}
			m_dirty = false;
		}
		return true;
	}
	
	bool getCachedBounds(size_t offset, size_t count, glm::vec3 & outMin, glm::vec3 & outMax) const {
		const u64 key = (u64(offset) << 32) | u64(count);
		auto it = m_aabbCache.find(key);
		if(it != m_aabbCache.end()) {
			outMin = it->second.first;
			outMax = it->second.second;
			return true;
		}
		glm::vec3 bmin(std::numeric_limits<float>::max());
		glm::vec3 bmax(std::numeric_limits<float>::lowest());
		for(size_t i = 0; i < count; i++) {
			const Vec3f & p = m_vertices[offset + i].p;
			bmin.x = std::min(bmin.x, p.x);
			bmin.y = std::min(bmin.y, p.y);
			bmin.z = std::min(bmin.z, p.z);
			bmax.x = std::max(bmax.x, p.x);
			bmax.y = std::max(bmax.y, p.y);
			bmax.z = std::max(bmax.z, p.z);
		}
		if(bmin.x <= bmax.x) {
			m_aabbCache.emplace(key, std::make_pair(bmin, bmax));
			outMin = bmin;
			outMax = bmax;
			return true;
		}
		return false;
	}
	
	SDLGpuRenderer * m_renderer;
	std::vector<Vertex> m_vertices;
	mutable SDL_GPUBuffer * m_persistentBuf = nullptr;
	mutable u32 m_persistentCap = 0;
	mutable bool m_dirty = true;
	mutable std::unordered_map<u64, std::pair<glm::vec3, glm::vec3>> m_aabbCache;
	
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
	, m_isBc5Normal(false)
	, m_prebakedMips(false)
	, m_normalPrebakedMips(false)
	, m_ormPrebakedMips(false)
	, m_gpuReady(false)
	, m_pendingUpload(false)
{ }

SDLGpuTexture::~SDLGpuTexture() {
	destroy();
	m_renderer->onTextureDestroyed(this);
}

bool SDLGpuTexture::adoptFinishedAsyncJob() {
	if(!m_asyncJob) {
		return true;
	}
	if(!m_asyncJob->finished.load(std::memory_order_acquire)) {
		return false;
	}
	if(m_asyncJob->albedo.valid) {
		m_stagingRgba = std::move(m_asyncJob->albedo.bytes);
		m_stagingMips = std::move(m_asyncJob->albedo.mips);
		m_prebakedMips = m_asyncJob->albedo.prebakedMips;
	}
	if(m_asyncJob->normal.valid) {
		m_normalStagingRgba = std::move(m_asyncJob->normal.bytes);
		m_normalStagingMips = std::move(m_asyncJob->normal.mips);
		m_normalPrebakedMips = m_asyncJob->normal.prebakedMips;
	}
	if(m_asyncJob->orm.valid) {
		m_ormStagingRgba = std::move(m_asyncJob->orm.bytes);
		m_ormStagingMips = std::move(m_asyncJob->orm.mips);
		m_ormPrebakedMips = m_asyncJob->orm.prebakedMips;
	}
	m_asyncJob.reset();
	return true;
}

bool SDLGpuTexture::tryRestoreFromResource() {
	if(m_filename.empty() || !g_resources || !m_renderer || !m_renderer->getDevice()) {
		return false;
	}
	
	std::string stem = m_filename.string();
	size_t dot = stem.find_last_of('.');
	if(dot != std::string::npos) {
		stem.resize(dot);
	}
	
	const bool allowBcn = m_renderer->supportsBcn();
	const bool wantSrgb = hasMipmaps() && !isIntensity() && m_renderer->supportsSrgbAlbedo();
	
	const fs::path * albedoDisk = nullptr;
	bool albedoIsDds = false;
	bool pngHeaderOpaque = false;
	DdsHeaderParsed albedoDds;
	u32 w = 0, h = 0, mips = 1;
	SDL_GPUTextureFormat gpuFmt = wantSrgb
	                              ? SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB
	                              : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	
	if(allowBcn) {
		res::path ddsRes(stem + ".dds");
		if(PakFile * pf = g_resources->getFile(ddsRes)) {
			if(const fs::path * dp = pf->diskPath()) {
				if(inspectDdsFileHeader(*dp, wantSrgb, albedoDds)) {
					albedoDisk = dp;
					albedoIsDds = true;
					w = albedoDds.width;
					h = albedoDds.height;
					mips = hasMipmaps() ? std::max<u32>(1u, albedoDds.mipCount) : 1u;
					gpuFmt = albedoDds.gpuFormat;
				}
			}
		}
	}
	
	if(!albedoDisk) {
		PakFile * pf = g_resources->getFile(m_filename);
		const fs::path * dp = pf ? pf->diskPath() : nullptr;
		if(!dp || !inspectPngOrImageHeader(*dp, w, h, &pngHeaderOpaque)) {
			return false;
		}
		albedoDisk = dp;
		albedoIsDds = false;
		mips = hasMipmaps() ? computeMipLevels(w, h) : 1u;
	} else if(albedoDds.miscFlags2 == 0u && !(m_flags & Texture::OpaqueHint) && !isIntensity()) {
		// Unstamped legacy .dds fallback: inspect sibling .png 26-byte IHDR if present
		res::path pngRes(stem + ".png");
		if(PakFile * pfPng = g_resources->getFile(pngRes)) {
			if(const fs::path * dpPng = pfPng->diskPath()) {
				u32 pw = 0, ph = 0;
				inspectPngOrImageHeader(*dpPng, pw, ph, &pngHeaderOpaque);
			}
		}
	}
	
	const bool isOpaque = !isIntensity()
	                      && (((m_flags & Texture::OpaqueHint) != 0)
	                          || (albedoIsDds && albedoDds.alphaOpaque)
	                          || pngHeaderOpaque);
	
	destroy();
	
	m_size = Vec2i(s32(w), s32(h));
	m_storedSize = m_size;
	m_format = isOpaque ? Image::Format_R8G8B8 : Image::Format_R8G8B8A8;
	m_mipLevels = mips;
	m_isHardwareSrgb = wantSrgb;
	m_prebakedMips = albedoIsDds;
	m_gpuReady = false;
	
	SDL_GPUTextureCreateInfo info = { };
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = gpuFmt;
	info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	if(!albedoIsDds && m_mipLevels > 1) {
		info.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
	}
	info.width = w;
	info.height = h;
	info.layer_count_or_depth = 1;
	info.num_levels = m_mipLevels;
	info.sample_count = SDL_GPU_SAMPLECOUNT_1;
	m_handle = SDL_CreateGPUTexture(m_renderer->getDevice(), &info);
	if(!m_handle) {
		return false;
	}
	
	classifySurfaceKind();
	
	auto job = std::make_shared<GpuAsyncTexJob>();
	job->albedoPath = *albedoDisk;
	job->albedoW = w;
	job->albedoH = h;
	job->albedoMips = m_mipLevels;
	job->albedoIsDds = albedoIsDds;
	job->albedoIntensity = isIntensity();
	
	if(hasMipmaps()) {
		auto prepareSidecar = [&](const char * ddsSuffix, const char * pngSuffix, u32 maxPngDim,
		                          SDL_GPUTexture * & outHandle, u32 & outMips, Vec2i & outSize,
		                          bool & outPrebaked, bool & outIsBc5,
		                          fs::path & jobPath, u32 & jobW, u32 & jobH, u32 & jobMips,
		                          bool & jobIsDds, bool & jobHas) {
			if(allowBcn) {
				res::path sDds(stem + ddsSuffix);
				if(PakFile * pf = g_resources->getFile(sDds)) {
					if(const fs::path * dp = pf->diskPath()) {
						DdsHeaderParsed ddsHdr;
						if(inspectDdsFileHeader(*dp, false, ddsHdr)) {
							SDL_GPUTextureCreateInfo sInfo = { };
							sInfo.type = SDL_GPU_TEXTURETYPE_2D;
							sInfo.format = ddsHdr.gpuFormat;
							sInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
							sInfo.width = ddsHdr.width;
							sInfo.height = ddsHdr.height;
							sInfo.layer_count_or_depth = 1;
							sInfo.num_levels = std::max<u32>(1u, ddsHdr.mipCount);
							sInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
							outHandle = SDL_CreateGPUTexture(m_renderer->getDevice(), &sInfo);
							if(outHandle) {
								outMips = sInfo.num_levels;
								outSize = Vec2i(s32(ddsHdr.width), s32(ddsHdr.height));
								outPrebaked = true;
								outIsBc5 = ddsHdr.isBc5;
								jobPath = *dp;
								jobW = ddsHdr.width;
								jobH = ddsHdr.height;
								jobMips = outMips;
								jobIsDds = true;
								jobHas = true;
								return;
							}
						}
					}
				}
			}
			res::path sPng(stem + pngSuffix);
			if(PakFile * pf = g_resources->getFile(sPng)) {
				if(const fs::path * dp = pf->diskPath()) {
					u32 sw = 0, sh = 0;
					if(inspectPngOrImageHeader(*dp, sw, sh)) {
						const u32 maxDim = std::max(sw, sh);
						if(maxDim > maxPngDim && maxPngDim > 0) {
							sw = std::max<u32>(1u, (sw * maxPngDim + maxDim / 2u) / maxDim);
							sh = std::max<u32>(1u, (sh * maxPngDim + maxDim / 2u) / maxDim);
						}
						const u32 smips = computeMipLevels(sw, sh);
						SDL_GPUTextureCreateInfo sInfo = { };
						sInfo.type = SDL_GPU_TEXTURETYPE_2D;
						sInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
						sInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (smips > 1 ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0u);
						sInfo.width = sw;
						sInfo.height = sh;
						sInfo.layer_count_or_depth = 1;
						sInfo.num_levels = smips;
						sInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
						outHandle = SDL_CreateGPUTexture(m_renderer->getDevice(), &sInfo);
						if(outHandle) {
							outMips = smips;
							outSize = Vec2i(s32(sw), s32(sh));
							outPrebaked = false;
							outIsBc5 = false;
							jobPath = *dp;
							jobW = sw;
							jobH = sh;
							jobMips = smips;
							jobIsDds = false;
							jobHas = true;
						}
					}
				}
			}
		};
		
		bool dummyBc5 = false;
		prepareSidecar("_normal.dds", "_normal.png", 1024u,
		               m_normalHandle, m_normalMipLevels, m_normalSize,
		               m_normalPrebakedMips, m_isBc5Normal,
		               job->normalPath, job->normalW, job->normalH, job->normalMips,
		               job->normalIsDds, job->hasNormal);
		prepareSidecar("_orm.dds", "_orm.png", 512u,
		               m_ormHandle, m_ormMipLevels, m_ormSize,
		               m_ormPrebakedMips, dummyBc5,
		               job->ormPath, job->ormW, job->ormH, job->ormMips,
		               job->ormIsDds, job->hasOrm);
	}
	
	m_asyncJob = job;
	m_pendingUpload = true;
	m_renderer->enqueueAsyncTextureJob(job);
	m_renderer->queueTextureUpload(this);
	return true;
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
	m_prebakedMips = false;
	m_gpuReady = false;
	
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
	
	// Vanilla+ PBR out-of-the-box: when no external 4x _normal/_orm sidecars exist (e.g. clean 5 MB Steam release),
	// synthesize clean, denoised Normal + ORM maps once on load for whitelisted stone, wood, metal & ice textures.
	if(!g_disableProceduralPbr && !m_normalHandle && !m_ormHandle && !m_stagingRgba.empty()
	   && m_storedSize.x >= 4 && m_storedSize.y >= 4) {
		const arx::sdlgpu::ProceduralPbrMaterial mat =
			arx::sdlgpu::classifyProceduralPbrMaterial(m_filename.string());
		if(mat != arx::sdlgpu::ProceduralPbrMaterial::None) {
			const u32 sw = u32(m_storedSize.x);
			const u32 sh = u32(m_storedSize.y);
			std::vector<u8> procNormal;
			std::vector<u8> procOrm;
			if(arx::sdlgpu::generateProceduralNormalAndOrm(m_stagingRgba.data(), sw, sh, mat, procNormal, procOrm)) {
				auto createProcTex = [&](std::vector<u8> && rgbaData, SDL_GPUTexture * & outHandle,
				                         u32 & outMips, Vec2i & outSize, std::vector<u8> & outStaging) {
					const u32 mips = computeMipLevels(sw, sh);
					SDL_GPUTextureCreateInfo info = { };
					info.type = SDL_GPU_TEXTURETYPE_2D;
					info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
					info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER
					             | (mips > 1 ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0u);
					info.width = sw;
					info.height = sh;
					info.layer_count_or_depth = 1;
					info.num_levels = mips;
					info.sample_count = SDL_GPU_SAMPLECOUNT_1;
					SDL_GPUTexture * tex = SDL_CreateGPUTexture(m_renderer->getDevice(), &info);
					if(tex) {
						outHandle = tex;
						outMips = mips;
						outSize = Vec2i(s32(sw), s32(sh));
						outStaging = std::move(rgbaData);
					}
				};
				createProcTex(std::move(procNormal), m_normalHandle, m_normalMipLevels, m_normalSize, m_normalStagingRgba);
				createProcTex(std::move(procOrm), m_ormHandle, m_ormMipLevels, m_ormSize, m_ormStagingRgba);
				m_isBc5Normal = false;
				m_normalPrebakedMips = false;
				m_ormPrebakedMips = false;
			}
		}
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
	m_gpuReady = false;
	m_isBc5Normal = false;
	m_prebakedMips = false;
	m_normalPrebakedMips = false;
	m_ormPrebakedMips = false;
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
	, m_shadowDepthFormat(SDL_GPU_TEXTUREFORMAT_D32_FLOAT)
	, m_uiDepthFormat(SDL_GPU_TEXTUREFORMAT_D32_FLOAT)
	, m_depthSampleable(false)
	, m_srgbAlbedoSupported(false)
	, m_bcnSupported(false)
	, m_hdrSupported(false)
	, m_requestedPostProcess(true)
	, m_postProcessEnabled(true)
	, m_remasterQuality(1)
	, m_renderScalePercent(72)
	, m_vsTL(nullptr)
	, m_vsSMY(nullptr)
	, m_vsSMY3(nullptr)
	, m_vsMesh(nullptr)
	, m_fsLegacy(nullptr)
	, m_fsLegacyOpaque(nullptr)
	, m_vsFullscreen(nullptr)
	, m_fsGtao(nullptr)
	, m_fsAoBlur(nullptr)
	, m_fsBloomPrefilter(nullptr)
	, m_fsBloomBlur(nullptr)
	, m_fsTonemap(nullptr)
	, m_vsShadowSMY(nullptr)
	, m_vsShadowTL(nullptr)
	, m_vsShadowMesh(nullptr)
	, m_fsShadowDepth(nullptr)
	, m_fsShadowOpaque(nullptr)
	, m_fsVolumetric(nullptr)
	, m_fsVolBlur(nullptr)
	, m_pipeGtao(nullptr)
	, m_pipeAoBlur(nullptr)
	, m_pipeBloomPrefilter(nullptr)
	, m_pipeBloomBlur(nullptr)
	, m_pipeTonemap(nullptr)
	, m_pipeUiDepthClear(nullptr)
	, m_pipeShadowClear(nullptr)
	, m_pipeShadowCutoutSMY(nullptr)
	, m_pipeShadowCutoutSMY3(nullptr)
	, m_pipeShadowCutoutTL(nullptr)
	, m_pipeShadowCutoutMesh(nullptr)
	, m_pipeShadowOpaqueSMY{ nullptr, nullptr }
	, m_pipeShadowOpaqueSMY3{ nullptr, nullptr }
	, m_pipeShadowOpaqueTL{ nullptr, nullptr }
	, m_pipeShadowOpaqueMesh{ nullptr, nullptr }
	, m_pipeVolumetric(nullptr)
	, m_pipeVolBlur(nullptr)
	, m_postLinearSampler(nullptr)
	, m_postNearestSampler(nullptr)
	, m_shadowCompareSampler(nullptr)
	, m_hdrTarget(nullptr)
	, m_depthTarget(nullptr)
	, m_uiDepthTarget(nullptr)
	, m_shadowAtlas(nullptr)
	, m_aoTarget(nullptr)
	, m_aoBlurTemp(nullptr)
	, m_volTarget(nullptr)
	, m_volBlurTemp(nullptr)
	, m_bloomNearA(nullptr)
	, m_bloomNearB(nullptr)
	, m_bloomWideA(nullptr)
	, m_bloomWideB(nullptr)
	, m_targetWidth(0)
	, m_targetHeight(0)
	, m_sceneWidth(0)
	, m_sceneHeight(0)
	, m_halfWidth(0)
	, m_halfHeight(0)
	, m_quarterWidth(0)
	, m_quarterHeight(0)
	, m_dummyWhiteTex(nullptr)
	, m_dummyMidGrayTex(nullptr)
	, m_dummyFlatNormalTex(nullptr)
	, m_dummyDefaultOrmTex(nullptr)
	, m_dummyShadowDepthTex(nullptr)
	, m_lightUniforms{}
	, m_smoothedEnvSky(0.025f, 0.024f, 0.028f)
	, m_smoothedEnvHorizon(0.024f, 0.022f, 0.022f)
	, m_smoothedEnvGround(0.012f, 0.011f, 0.012f)
	, m_prevEnvCamPos(0.f)
	, m_prevEnvTicksMs(0)
	, m_envProbeInitialized(false)
	, m_prevShadowPositions{ Vec3f(0.f), Vec3f(0.f), Vec3f(0.f), Vec3f(0.f) }
	, m_prevShadowCount(0)
	, m_shadowSlotCache{}
	, m_shadowAtlasValid(false)
	, m_frameCounter(0)
	, m_asyncInFlight(0)
	, m_asyncStop(false)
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
	, m_sceneHadAntialiasing(false)
	, m_hasRenderedOffscreen(false)
{ }

SDLGpuRenderer::~SDLGpuRenderer() {
	stopAsyncLoaderThreads();
	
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
		if(m_pipeUiDepthClear) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeUiDepthClear);
		if(m_pipeShadowClear) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowClear);
		if(m_pipeShadowCutoutSMY) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowCutoutSMY);
		if(m_pipeShadowCutoutSMY3) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowCutoutSMY3);
		if(m_pipeShadowCutoutTL) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowCutoutTL);
		if(m_pipeShadowCutoutMesh) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowCutoutMesh);
		for(int c = 0; c < 2; c++) {
			if(m_pipeShadowOpaqueSMY[c]) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowOpaqueSMY[c]);
			if(m_pipeShadowOpaqueSMY3[c]) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowOpaqueSMY3[c]);
			if(m_pipeShadowOpaqueTL[c]) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowOpaqueTL[c]);
			if(m_pipeShadowOpaqueMesh[c]) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeShadowOpaqueMesh[c]);
		}
		if(m_pipeVolumetric) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeVolumetric);
		if(m_pipeVolBlur) SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeVolBlur);
		
		for(auto & [key, sampler] : m_samplers) {
			SDL_ReleaseGPUSampler(m_device, sampler);
		}
		m_samplers.clear();
		
		if(m_postLinearSampler) SDL_ReleaseGPUSampler(m_device, m_postLinearSampler);
		if(m_postNearestSampler) SDL_ReleaseGPUSampler(m_device, m_postNearestSampler);
		if(m_shadowCompareSampler) SDL_ReleaseGPUSampler(m_device, m_shadowCompareSampler);
		
		releaseRenderTargets();
		
		if(m_dummyWhiteTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyWhiteTex);
			m_dummyWhiteTex = nullptr;
		}
		if(m_dummyMidGrayTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyMidGrayTex);
			m_dummyMidGrayTex = nullptr;
		}
		if(m_dummyFlatNormalTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyFlatNormalTex);
			m_dummyFlatNormalTex = nullptr;
		}
		if(m_dummyDefaultOrmTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyDefaultOrmTex);
			m_dummyDefaultOrmTex = nullptr;
		}
		if(m_dummyShadowDepthTex) {
			SDL_ReleaseGPUTexture(m_device, m_dummyShadowDepthTex);
			m_dummyShadowDepthTex = nullptr;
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
		for(auto & [id, pm] : m_persistentMeshes) {
			if(pm.vb) SDL_ReleaseGPUBuffer(m_device, pm.vb);
			if(pm.ib) SDL_ReleaseGPUBuffer(m_device, pm.ib);
		}
		m_persistentMeshes.clear();
		m_pendingBufferUploads.clear();
		for(SDL_GPUBuffer * b : m_deferredBufferReleases) {
			if(b) SDL_ReleaseGPUBuffer(m_device, b);
		}
		m_deferredBufferReleases.clear();
		clearGlbMeshOverrideCache();
		
		if(m_vsTL) SDL_ReleaseGPUShader(m_device, m_vsTL);
		if(m_vsSMY) SDL_ReleaseGPUShader(m_device, m_vsSMY);
		if(m_vsSMY3) SDL_ReleaseGPUShader(m_device, m_vsSMY3);
		if(m_vsMesh) SDL_ReleaseGPUShader(m_device, m_vsMesh);
		if(m_fsLegacy) SDL_ReleaseGPUShader(m_device, m_fsLegacy);
		if(m_fsLegacyOpaque) SDL_ReleaseGPUShader(m_device, m_fsLegacyOpaque);
		if(m_vsFullscreen) SDL_ReleaseGPUShader(m_device, m_vsFullscreen);
		if(m_fsGtao) SDL_ReleaseGPUShader(m_device, m_fsGtao);
		if(m_fsAoBlur) SDL_ReleaseGPUShader(m_device, m_fsAoBlur);
		if(m_fsBloomPrefilter) SDL_ReleaseGPUShader(m_device, m_fsBloomPrefilter);
		if(m_fsBloomBlur) SDL_ReleaseGPUShader(m_device, m_fsBloomBlur);
		if(m_fsTonemap) SDL_ReleaseGPUShader(m_device, m_fsTonemap);
		if(m_vsShadowSMY) SDL_ReleaseGPUShader(m_device, m_vsShadowSMY);
		if(m_vsShadowTL) SDL_ReleaseGPUShader(m_device, m_vsShadowTL);
		if(m_vsShadowMesh) SDL_ReleaseGPUShader(m_device, m_vsShadowMesh);
		if(m_fsShadowDepth) SDL_ReleaseGPUShader(m_device, m_fsShadowDepth);
		if(m_fsShadowOpaque) SDL_ReleaseGPUShader(m_device, m_fsShadowOpaque);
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
	
	SDL_GPUTextureFormat swapFmt = SDL_GetGPUSwapchainTextureFormat(m_device, m_window);
	if(swapFmt != SDL_GPU_TEXTUREFORMAT_INVALID) {
		m_colorFormat = swapFmt;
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
	
	if(SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D16_UNORM,
	                                SDL_GPU_TEXTURETYPE_2D, depthSampleUsage)) {
		m_shadowDepthFormat = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
	} else {
		m_shadowDepthFormat = m_depthFormat;
	}
	if(SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D16_UNORM,
	                                SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
		m_uiDepthFormat = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
	} else {
		m_uiDepthFormat = m_depthFormat;
	}
	
	const SDL_GPUTextureUsageFlags hdrUsage =
		SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	if(SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT,
	                                SDL_GPU_TEXTURETYPE_2D, hdrUsage)) {
		m_hdrFormat = SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT;
		m_hdrSupported = true;
	} else {
		m_hdrFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
		m_hdrSupported = SDL_GPUTextureSupportsFormat(m_device, m_hdrFormat, SDL_GPU_TEXTURETYPE_2D, hdrUsage);
	}
	
	m_requestedPostProcess = config.video.remasterGraphics;
	m_remasterQuality = (g_cliRemasterQuality >= 0) ? g_cliRemasterQuality : glm::clamp(config.video.remasterQuality, 0, 2);
	m_renderScalePercent = (g_cliRenderScale >= 0) ? g_cliRenderScale
	                       : ((config.video.renderScale <= 0) ? 0 : glm::clamp(config.video.renderScale, 50, 100));
	m_postProcessEnabled = m_hdrSupported && m_requestedPostProcess && !g_disablePostProcess;
	
	const SDL_GPUTextureUsageFlags srgbMipUsage =
		SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
	m_srgbAlbedoSupported = SDL_GPUTextureSupportsFormat(m_device,
	                                                     SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB,
	                                                     SDL_GPU_TEXTURETYPE_2D, srgbMipUsage);
	
	m_bcnSupported =
		SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB,
		                             SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER) &&
		SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM,
		                             SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER) &&
		SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM,
		                             SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER) &&
		SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM,
		                             SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	
	startAsyncLoaderThreads();
	
	LogInfo << "Using SDL_GPU backend: " << driver
	        << " (HDR:" << (m_postProcessEnabled ? (m_hdrFormat == SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT ? "R11G11B10" : "RGBA16F") : "off")
	        << ", Preset:" << m_remasterQuality
	        << ", 3DScale:" << (m_renderScalePercent == 0 ? std::string("Auto") : (std::to_string(m_renderScalePercent) + "%"))
	        << ", BCn:" << (m_bcnSupported ? "on" : "off")
	        << ", sRGB-Mip:" << (m_srgbAlbedoSupported ? "on" : "off") << ")";
	CrashHandler::setVariable("GPU backend", std::string("SDL_GPU (") + driver + ")");
	credits::setLibraryCredits("graphics", std::string("SDL_GPU (") + driver + ")");
	
	return true;
}

void SDLGpuRenderer::startAsyncLoaderThreads() {
	if(!m_loaderThreads.empty()) {
		return;
	}
	m_asyncStop = false;
	m_asyncInFlight = 0;
	for(int i = 0; i < 2; i++) {
		m_loaderThreads.emplace_back(&SDLGpuRenderer::asyncLoaderLoop, this);
	}
}

void SDLGpuRenderer::stopAsyncLoaderThreads() {
	if(m_loaderThreads.empty()) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_asyncMutex);
		m_asyncQueue.clear();
		m_asyncStop = true;
	}
	m_asyncCv.notify_all();
	for(std::thread & t : m_loaderThreads) {
		if(t.joinable()) {
			t.join();
		}
	}
	m_loaderThreads.clear();
}

void SDLGpuRenderer::enqueueAsyncTextureJob(std::shared_ptr<GpuAsyncTexJob> job) {
	if(!job) {
		return;
	}
	if(m_loaderThreads.empty()) {
		if(job->albedoIsDds) {
			loadDdsPlaneFromDisk(job->albedoPath, job->albedoMips, job->albedo);
		} else {
			loadPngPlaneFromDisk(job->albedoPath, job->albedoW, job->albedoH, job->albedoIntensity, job->albedo);
		}
		if(job->hasNormal) {
			if(job->normalIsDds) {
				loadDdsPlaneFromDisk(job->normalPath, job->normalMips, job->normal);
			} else {
				loadPngPlaneFromDisk(job->normalPath, job->normalW, job->normalH, false, job->normal);
			}
		}
		if(job->hasOrm) {
			if(job->ormIsDds) {
				loadDdsPlaneFromDisk(job->ormPath, job->ormMips, job->orm);
			} else {
				loadPngPlaneFromDisk(job->ormPath, job->ormW, job->ormH, false, job->orm);
			}
		}
		job->finished.store(true, std::memory_order_release);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_asyncMutex);
		m_asyncQueue.push_back(std::move(job));
	}
	m_asyncCv.notify_one();
}

void SDLGpuRenderer::asyncLoaderLoop() {
	for(;;) {
		std::shared_ptr<GpuAsyncTexJob> job;
		{
			std::unique_lock<std::mutex> lock(m_asyncMutex);
			m_asyncCv.wait(lock, [this]() { return m_asyncStop || !m_asyncQueue.empty(); });
			if(m_asyncStop && m_asyncQueue.empty()) {
				return;
			}
			job = std::move(m_asyncQueue.front());
			m_asyncQueue.pop_front();
			m_asyncInFlight++;
		}
		
		if(job) {
			if(job->albedoIsDds) {
				loadDdsPlaneFromDisk(job->albedoPath, job->albedoMips, job->albedo);
			} else {
				loadPngPlaneFromDisk(job->albedoPath, job->albedoW, job->albedoH, job->albedoIntensity, job->albedo);
			}
			if(job->hasNormal) {
				if(job->normalIsDds) {
					loadDdsPlaneFromDisk(job->normalPath, job->normalMips, job->normal);
				} else {
					loadPngPlaneFromDisk(job->normalPath, job->normalW, job->normalH, false, job->normal);
				}
			}
			if(job->hasOrm) {
				if(job->ormIsDds) {
					loadDdsPlaneFromDisk(job->ormPath, job->ormMips, job->orm);
				} else {
					loadPngPlaneFromDisk(job->ormPath, job->ormW, job->ormH, false, job->orm);
				}
			}
			job->finished.store(true, std::memory_order_release);
		}
		
		{
			std::lock_guard<std::mutex> lock(m_asyncMutex);
			if(m_asyncInFlight > 0) {
				m_asyncInFlight--;
			}
			if(m_asyncQueue.empty() && m_asyncInFlight == 0) {
				m_asyncDoneCv.notify_all();
			}
		}
	}
}

void SDLGpuRenderer::waitForAllAsyncTextureJobs() {
	if(m_loaderThreads.empty()) {
		return;
	}
	std::unique_lock<std::mutex> lock(m_asyncMutex);
	m_asyncDoneCv.wait(lock, [this]() { return m_asyncQueue.empty() && m_asyncInFlight == 0; });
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
	m_vsMesh = loadShader(arx_mesh_vert_spirv, sizeof(arx_mesh_vert_spirv),
	                      arx_mesh_vert_msl, sizeof(arx_mesh_vert_msl) - 1,
	                      SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_fsLegacy = loadShader(arx_legacy_frag_spirv, sizeof(arx_legacy_frag_spirv),
	                        arx_legacy_frag_msl, sizeof(arx_legacy_frag_msl) - 1,
	                        SDL_GPU_SHADERSTAGE_FRAGMENT, 6, 2);
	m_fsLegacyOpaque = loadShader(arx_legacy_opaque_frag_spirv, sizeof(arx_legacy_opaque_frag_spirv),
	                              arx_legacy_opaque_frag_msl, sizeof(arx_legacy_opaque_frag_msl) - 1,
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
	                         SDL_GPU_SHADERSTAGE_FRAGMENT, 6, 1);
	m_vsShadowSMY = loadShader(arx_shadow_smy_vert_spirv, sizeof(arx_shadow_smy_vert_spirv),
	                           arx_shadow_smy_vert_msl, sizeof(arx_shadow_smy_vert_msl) - 1,
	                           SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_vsShadowTL = loadShader(arx_shadow_tl_vert_spirv, sizeof(arx_shadow_tl_vert_spirv),
	                          arx_shadow_tl_vert_msl, sizeof(arx_shadow_tl_vert_msl) - 1,
	                          SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_vsShadowMesh = loadShader(arx_shadow_mesh_vert_spirv, sizeof(arx_shadow_mesh_vert_spirv),
	                            arx_shadow_mesh_vert_msl, sizeof(arx_shadow_mesh_vert_msl) - 1,
	                            SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	m_fsShadowDepth = loadShader(arx_shadow_depth_frag_spirv, sizeof(arx_shadow_depth_frag_spirv),
	                             arx_shadow_depth_frag_msl, sizeof(arx_shadow_depth_frag_msl) - 1,
	                             SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
	m_fsShadowOpaque = loadShader(arx_shadow_opaque_frag_spirv, sizeof(arx_shadow_opaque_frag_spirv),
	                              arx_shadow_opaque_frag_msl, sizeof(arx_shadow_opaque_frag_msl) - 1,
	                              SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
	m_fsVolumetric = loadShader(arx_volumetric_frag_spirv, sizeof(arx_volumetric_frag_spirv),
	                            arx_volumetric_frag_msl, sizeof(arx_volumetric_frag_msl) - 1,
	                            SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
	m_fsVolBlur = loadShader(arx_vol_blur_frag_spirv, sizeof(arx_vol_blur_frag_spirv),
	                         arx_vol_blur_frag_msl, sizeof(arx_vol_blur_frag_msl) - 1,
	                         SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
}

void SDLGpuRenderer::createPostProcessPipelines() {
	if(m_windowClaimed && m_window) {
		SDL_GPUTextureFormat swapFmt = SDL_GetGPUSwapchainTextureFormat(m_device, m_window);
		if(swapFmt != SDL_GPU_TEXTUREFORMAT_INVALID) {
			m_colorFormat = swapFmt;
		}
	}
	auto makePostPipe = [&](SDL_GPUShader * fs, SDL_GPUTextureFormat targetFormat,
	                        bool attachUiDepth = false) -> SDL_GPUGraphicsPipeline * {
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
		info.target_info.has_depth_stencil_target = attachUiDepth;
		if(attachUiDepth) {
			info.target_info.depth_stencil_format = m_uiDepthFormat;
		}
		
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
	m_pipeTonemap = makePostPipe(m_fsTonemap, m_colorFormat, true);
	m_pipeVolumetric = makePostPipe(m_fsVolumetric, m_hdrFormat);
	m_pipeVolBlur = makePostPipe(m_fsVolBlur, m_hdrFormat);
	
	// In-pass depth-clear pipelines (keep unified TBDR render pass open without DRAM flush!)
	if(m_vsFullscreen && m_fsShadowOpaque) {
		SDL_GPUColorTargetDescription maskedColor = { };
		maskedColor.format = m_colorFormat;
		maskedColor.blend_state.enable_blend = false;
		maskedColor.blend_state.enable_color_write_mask = true;
		maskedColor.blend_state.color_write_mask = 0;
		
		SDL_GPUGraphicsPipelineCreateInfo uiClear = { };
		uiClear.vertex_shader = m_vsFullscreen;
		uiClear.fragment_shader = m_fsShadowOpaque;
		uiClear.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		uiClear.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
		uiClear.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
		uiClear.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
		uiClear.depth_stencil_state.enable_depth_test = true;
		uiClear.depth_stencil_state.enable_depth_write = true;
		uiClear.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
		uiClear.target_info.color_target_descriptions = &maskedColor;
		uiClear.target_info.num_color_targets = 1;
		uiClear.target_info.has_depth_stencil_target = true;
		uiClear.target_info.depth_stencil_format = m_uiDepthFormat;
		m_pipeUiDepthClear = SDL_CreateGPUGraphicsPipeline(m_device, &uiClear);
		
		SDL_GPUGraphicsPipelineCreateInfo shClear = uiClear;
		shClear.target_info.color_target_descriptions = nullptr;
		shClear.target_info.num_color_targets = 0;
		shClear.target_info.depth_stencil_format = m_shadowDepthFormat;
		m_pipeShadowClear = SDL_CreateGPUGraphicsPipeline(m_device, &shClear);
	}
	
	auto makeShadowPipe = [&](SDL_GPUShader * vs, SDL_GPUShader * fs, Uint32 pitch,
	                          SDL_GPUVertexElementFormat posFmt, Uint32 posOffset, Uint32 uvOffset,
	                          SDL_GPUCullMode cullMode) -> SDL_GPUGraphicsPipeline * {
		if(!vs || !fs) {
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
		info.fragment_shader = fs;
		info.vertex_input_state.vertex_buffer_descriptions = &vbDesc;
		info.vertex_input_state.num_vertex_buffers = 1;
		info.vertex_input_state.vertex_attributes = attrs;
		info.vertex_input_state.num_vertex_attributes = 2;
		info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
		info.rasterizer_state.cull_mode = cullMode;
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
		info.target_info.depth_stencil_format = m_shadowDepthFormat;
		
		SDL_GPUGraphicsPipeline * pipe = SDL_CreateGPUGraphicsPipeline(m_device, &info);
		if(!pipe) {
			LogError << "Failed to create shadow pipeline: " << SDL_GetError();
		}
		return pipe;
	};
	
	m_pipeShadowCutoutSMY = makeShadowPipe(m_vsShadowSMY, m_fsShadowDepth, Uint32(sizeof(SMY_VERTEX)),
	                                       SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
	                                       Uint32(offsetof(SMY_VERTEX, p)), Uint32(offsetof(SMY_VERTEX, uv)),
	                                       SDL_GPU_CULLMODE_NONE);
	m_pipeShadowCutoutSMY3 = makeShadowPipe(m_vsShadowSMY, m_fsShadowDepth, Uint32(sizeof(SMY_VERTEX3)),
	                                        SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
	                                        Uint32(offsetof(SMY_VERTEX3, p)), Uint32(offsetof(SMY_VERTEX3, uv)),
	                                        SDL_GPU_CULLMODE_NONE);
	m_pipeShadowCutoutTL = makeShadowPipe(m_vsShadowTL, m_fsShadowDepth, Uint32(sizeof(TexturedVertex)),
	                                      SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
	                                      Uint32(offsetof(TexturedVertex, p)), Uint32(offsetof(TexturedVertex, uv)),
	                                      SDL_GPU_CULLMODE_NONE);
	m_pipeShadowCutoutMesh = makeShadowPipe(m_vsShadowMesh, m_fsShadowDepth, Uint32(sizeof(GpuMeshVertex)),
	                                        SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
	                                        Uint32(offsetof(GpuMeshVertex, pos)), Uint32(offsetof(GpuMeshVertex, uv)),
	                                        SDL_GPU_CULLMODE_NONE);
	
	for(int c = 0; c < 2; c++) {
		SDL_GPUCullMode cm = (c == 1) ? SDL_GPU_CULLMODE_BACK : SDL_GPU_CULLMODE_NONE;
		m_pipeShadowOpaqueSMY[c] = makeShadowPipe(m_vsShadowSMY, m_fsShadowOpaque, Uint32(sizeof(SMY_VERTEX)),
		                                          SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
		                                          Uint32(offsetof(SMY_VERTEX, p)), Uint32(offsetof(SMY_VERTEX, uv)), cm);
		m_pipeShadowOpaqueSMY3[c] = makeShadowPipe(m_vsShadowSMY, m_fsShadowOpaque, Uint32(sizeof(SMY_VERTEX3)),
		                                           SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
		                                           Uint32(offsetof(SMY_VERTEX3, p)), Uint32(offsetof(SMY_VERTEX3, uv)), cm);
		m_pipeShadowOpaqueTL[c] = makeShadowPipe(m_vsShadowTL, m_fsShadowOpaque, Uint32(sizeof(TexturedVertex)),
		                                         SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
		                                         Uint32(offsetof(TexturedVertex, p)), Uint32(offsetof(TexturedVertex, uv)), cm);
		m_pipeShadowOpaqueMesh[c] = makeShadowPipe(m_vsShadowMesh, m_fsShadowOpaque, Uint32(sizeof(GpuMeshVertex)),
		                                           SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
		                                           Uint32(offsetof(GpuMeshVertex, pos)), Uint32(offsetof(GpuMeshVertex, uv)), cm);
	}
	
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
	
	SDL_GPUSamplerCreateInfo cmpInfo = linInfo;
	cmpInfo.enable_compare = true;
	cmpInfo.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
	m_shadowCompareSampler = SDL_CreateGPUSampler(m_device, &cmpInfo);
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
	m_dummyMidGrayTex = SDL_CreateGPUTexture(m_device, &texInfo);
	m_dummyFlatNormalTex = SDL_CreateGPUTexture(m_device, &texInfo);
	m_dummyDefaultOrmTex = SDL_CreateGPUTexture(m_device, &texInfo);
	
	if(m_depthSampleable) {
		SDL_GPUTextureCreateInfo depthDummyInfo = texInfo;
		depthDummyInfo.format = m_shadowDepthFormat;
		depthDummyInfo.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
		m_dummyShadowDepthTex = SDL_CreateGPUTexture(m_device, &depthDummyInfo);
	}
	
	SDL_GPUTransferBufferCreateInfo tbInfo = { };
	tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tbInfo.size = 64;
	SDL_GPUTransferBuffer * tb = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
	u8 * ptr = static_cast<u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, false));
	if(ptr) {
		const u8 white[4] = { 255, 255, 255, 255 };
		const u8 midGray[4] = { 136, 130, 122, 255 };
		const u8 flatNormal[4] = { 128, 128, 255, 255 };
		const u8 defaultOrm[4] = { 255, 190, 0, 255 };
		std::memcpy(ptr + 0, white, 4);
		std::memcpy(ptr + 16, flatNormal, 4);
		std::memcpy(ptr + 32, defaultOrm, 4);
		std::memcpy(ptr + 48, midGray, 4);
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
	upload1x1(m_dummyMidGrayTex, 48);
	SDL_EndGPUCopyPass(copy);
	
	if(m_dummyShadowDepthTex) {
		SDL_GPUDepthStencilTargetInfo dClear = { };
		dClear.texture = m_dummyShadowDepthTex;
		dClear.clear_depth = 1.f;
		dClear.load_op = SDL_GPU_LOADOP_CLEAR;
		dClear.store_op = SDL_GPU_STOREOP_STORE;
		dClear.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		dClear.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass * dp = SDL_BeginGPURenderPass(cmd, nullptr, 0, &dClear);
		if(dp) {
			SDL_EndGPURenderPass(dp);
		}
	}
	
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

void SDLGpuRenderer::setRemasterQuality(int quality, int renderScalePercent) {
	m_remasterQuality = glm::clamp(quality, 0, 2);
	m_renderScalePercent = (renderScalePercent <= 0) ? 0 : glm::clamp(renderScalePercent, 50, 100);
}

void SDLGpuRenderer::ensureRenderTargets(u32 width, u32 height) {
	m_postProcessEnabled = m_hdrSupported && m_requestedPostProcess && !g_disablePostProcess;
	if(width == 0 || height == 0) {
		return;
	}
	const int effectivePct = arx::sdlgpu::computeEffectiveRenderScale(width, height, m_remasterQuality, m_renderScalePercent);
	const float scale = m_postProcessEnabled ? (float(effectivePct) * 0.01f) : 1.0f;
	const u32 desiredSceneW = m_postProcessEnabled
	                          ? std::max<u32>(320u, (u32(std::lround(float(width) * scale)) + 1u) & ~1u)
	                          : width;
	const u32 desiredSceneH = m_postProcessEnabled
	                          ? std::max<u32>(200u, (u32(std::lround(float(height) * scale)) + 1u) & ~1u)
	                          : height;
	const bool needHdrTargets = m_postProcessEnabled && !m_hdrTarget;
	const bool needAoTargets = m_postProcessEnabled && m_depthSampleable && (m_remasterQuality >= 1) && !m_aoTarget;
	if(m_uiDepthTarget && !needHdrTargets && !needAoTargets
	   && m_targetWidth == width && m_targetHeight == height
	   && m_sceneWidth == desiredSceneW && m_sceneHeight == desiredSceneH) {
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
	
	m_uiDepthTarget = makeTex(width, height, m_uiDepthFormat, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
	
	m_sceneWidth = desiredSceneW;
	m_sceneHeight = desiredSceneH;
	m_halfWidth = std::max<u32>(u32(1), m_sceneWidth / u32(2));
	m_halfHeight = std::max<u32>(u32(1), m_sceneHeight / u32(2));
	m_quarterWidth = std::max<u32>(u32(1), m_sceneWidth / u32(4));
	m_quarterHeight = std::max<u32>(u32(1), m_sceneHeight / u32(4));
	
	if(m_postProcessEnabled) {
		m_depthTarget = makeTex(m_sceneWidth, m_sceneHeight, m_depthFormat, depthUsage);
		m_hdrTarget = makeTex(m_sceneWidth, m_sceneHeight, m_hdrFormat, colorUsage);
		if(m_depthSampleable && m_remasterQuality >= 1) {
			m_aoTarget = makeTex(m_halfWidth, m_halfHeight, SDL_GPU_TEXTUREFORMAT_R8_UNORM, colorUsage);
			m_aoBlurTemp = makeTex(m_halfWidth, m_halfHeight, SDL_GPU_TEXTUREFORMAT_R8_UNORM, colorUsage);
			m_volTarget = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
			m_volBlurTemp = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		}
		m_bloomNearA = makeTex(m_halfWidth, m_halfHeight, m_hdrFormat, colorUsage);
		m_bloomNearB = makeTex(m_halfWidth, m_halfHeight, m_hdrFormat, colorUsage);
		m_bloomWideA = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		m_bloomWideB = makeTex(m_quarterWidth, m_quarterHeight, m_hdrFormat, colorUsage);
		if(m_depthSampleable) {
			const SDL_GPUTextureUsageFlags shadowUsage =
				SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
			m_shadowAtlas = makeTex(3072u, 2048u, m_shadowDepthFormat, shadowUsage);
		}
	}
	
	m_targetWidth = width;
	m_targetHeight = height;
	m_shadowAtlasValid = false;
	for(auto & sc : m_shadowSlotCache) {
		sc.valid = false;
	}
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
	rel(m_depthTarget);
	rel(m_uiDepthTarget);
	rel(m_shadowAtlas);
	rel(m_aoTarget);
	rel(m_aoBlurTemp);
	rel(m_volTarget);
	rel(m_volBlurTemp);
	rel(m_bloomNearA);
	rel(m_bloomNearB);
	rel(m_bloomWideA);
	rel(m_bloomWideB);
	m_targetWidth = 0;
	m_targetHeight = 0;
	m_sceneWidth = 0;
	m_sceneHeight = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_quarterWidth = 0;
	m_quarterHeight = 0;
	m_shadowAtlasValid = false;
	for(auto & sc : m_shadowSlotCache) {
		sc.valid = false;
	}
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
	if(enable && config.video.antialiasing && m_in3DScene) {
		m_sceneHadAntialiasing = true;
	}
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

float SDLGpuRenderer::clampStageLodBias(float rawBias, float effAniso) const {
	if(effAniso >= 4.f) {
		return glm::clamp(rawBias, -0.15f, 0.5f);
	}
	return glm::clamp(rawBias, 0.f, 0.75f);
}

u32 SDLGpuRenderer::makeSamplerKey(TextureStage::WrapMode wrapMode,
                                   TextureStage::FilterMode minFilter,
                                   TextureStage::FilterMode magFilter,
                                   bool hasMipmaps, float lodBias, float maxAnisoCap) const {
	float effAniso = glm::clamp(std::min(m_maxAnisotropy, maxAnisoCap), 1.f, 16.f);
	u32 wrap = u32(wrapMode) & 0x3u;
	u32 minF = u32(minFilter) & 0x1u;
	u32 magF = u32(magFilter) & 0x1u;
	u32 hasMip = hasMipmaps ? 1u : 0u;
	u32 aniso = u32(glm::clamp(int(std::lround(effAniso)), 1, 16)) & 0x1Fu;
	s32 biasQ = glm::clamp(int(std::lround(lodBias * 4.f)), -32, 31) + 32;
	return wrap | (minF << 2) | (magF << 3) | (hasMip << 4) | (aniso << 5) | (u32(biasQ & 0x3F) << 10);
}

SDL_GPUSampler * SDLGpuRenderer::getOrCreateSampler(u32 key, TextureStage::WrapMode wrap,
                                                    TextureStage::FilterMode minF,
                                                    TextureStage::FilterMode magF,
                                                    bool hasMipmaps, float lodBias, float maxAnisoCap) {
	auto it = m_samplers.find(key);
	if(it != m_samplers.end()) {
		return it->second;
	}
	
	float effAniso = glm::clamp(std::min(m_maxAnisotropy, maxAnisoCap), 1.f, 16.f);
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
	info.enable_anisotropy = hasMipmaps && (effAniso > 1.f);
	info.max_anisotropy = effAniso;
	
	SDL_GPUSampler * sampler = SDL_CreateGPUSampler(m_device, &info);
	if(!sampler) {
		LogError << "SDL_CreateGPUSampler failed: " << SDL_GetError();
		return nullptr;
	}
	m_samplers.emplace(key, sampler);
	return sampler;
}

SDL_GPUBuffer * SDLGpuRenderer::createOrUpdateStaticVertexBuffer(SDL_GPUBuffer * existing, u32 & existingCap,
                                                                 const void * data, u32 byteSize) {
	if(!m_device || !data || byteSize == 0) {
		return nullptr;
	}
	SDL_GPUBuffer * buf = existing;
	if(!buf || byteSize > existingCap) {
		if(buf) {
			releasePersistentBuffer(buf);
		}
		SDL_GPUBufferCreateInfo bi = { };
		bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
		bi.size = byteSize;
		buf = SDL_CreateGPUBuffer(m_device, &bi);
		if(!buf) {
			return nullptr;
		}
		existingCap = byteSize;
	}
	// Replace any pending upload targeting the same buffer to avoid duplicate uploads within a frame
	for(PendingBufferUpload & p : m_pendingBufferUploads) {
		if(p.dstBuf == buf) {
			p.bytes.resize(byteSize);
			std::memcpy(p.bytes.data(), data, byteSize);
			return buf;
		}
	}
	PendingBufferUpload up;
	up.dstBuf = buf;
	up.bytes.resize(byteSize);
	std::memcpy(up.bytes.data(), data, byteSize);
	m_pendingBufferUploads.push_back(std::move(up));
	return buf;
}

void SDLGpuRenderer::releasePersistentBuffer(SDL_GPUBuffer * buf) {
	if(!buf) {
		return;
	}
	m_pendingBufferUploads.erase(
		std::remove_if(m_pendingBufferUploads.begin(), m_pendingBufferUploads.end(),
		               [buf](const PendingBufferUpload & u) { return u.dstBuf == buf; }),
		m_pendingBufferUploads.end());
	if(m_device) {
		m_deferredBufferReleases.push_back(buf);
	}
}

void SDLGpuRenderer::recordDrawPersistent(VertexLayout layout, Primitive primitive, SDL_GPUBuffer * customVb,
                                          u32 vertexByteOffset, size_t nvertices,
                                          const unsigned short * indices, size_t nindices,
                                          bool hasBounds, const glm::vec3 & aabbMin, const glm::vec3 & aabbMax) {
	if(!customVb || nvertices == 0 || !isInitialized()) {
		return;
	}
	
	DrawCmd cmd = { };
	cmd.layout = layout;
	cmd.fillMode = m_fillMode;
	cmd.state = m_state;
	cmd.inHdr = m_in3DScene && m_postProcessEnabled;
	cmd.viewport = m_viewport;
	cmd.scissor = m_scissor;
	cmd.customVertexBuf = customVb;
	cmd.customIndexBuf = nullptr;
	cmd.vertexByteOffset = vertexByteOffset;
	cmd.vertexCount = u32(nvertices);
	cmd.hasWorldBounds = cmd.inHdr && hasBounds;
	cmd.aabbMin = aabbMin;
	cmd.aabbMax = aabbMax;
	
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
	
	float vw = float(std::max<int>(1, int(m_viewport.width())));
	float vh = float(std::max<int>(1, int(m_viewport.height())));
	static glm::mat4 s_lastViewP(0.f);
	static glm::mat4 s_lastProjP(0.f);
	static glm::mat4 s_cachedVPP(1.f);
	static glm::mat4 s_cachedInvVPP(1.f);
	if(m_view != s_lastViewP || m_projection != s_lastProjP) {
		s_lastViewP = m_view;
		s_lastProjP = m_projection;
		s_cachedVPP = m_projection * m_view;
		s_cachedInvVPP = glm::inverse(s_cachedVPP);
	}
	cmd.vsUniforms.viewProj = s_cachedVPP;
	cmd.vsUniforms.view = m_view;
	cmd.vsUniforms.invViewProj = s_cachedInvVPP;
	cmd.vsUniforms.viewportScale = glm::vec4(2.f / vw, -2.f / vh, -1.f + 1.f / vw, 1.f - 1.f / vh);
	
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
	const float albedoAnisoCap = (m_remasterQuality <= 0) ? 4.f : ((m_remasterQuality == 1) ? 8.f : 16.f);
	const float normalAnisoCap = (m_remasterQuality <= 0) ? 1.f : 4.f;
	cmd.normalSamplerKey = 0;
	cmd.ormSamplerKey = 0;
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
				if(tex->isIntensity()) intensityMask |= (1u << i);
				if(tex->isHardwareSrgb()) intensityMask |= (256u << i);
				if(i == 0) {
					if(tex->hasNormalMap()) {
						intensityMask |= 8u;
						if(tex->isBc5Normal()) intensityMask |= 2048u;
					}
					if(tex->hasOrmMap()) intensityMask |= 16u;
					intensityMask |= (u32(tex->getSurfaceKind()) & 7u) << 5u;
				}
			} else {
				colorOps[i] = 0;
				alphaOps[i] = 0;
			}
			bool hasMip = tex && (tex->getMipLevels() > 1);
			float effAniso = std::min(m_maxAnisotropy, albedoAnisoCap);
			float effBias = clampStageLodBias(stage->getMipMapLODBias(), effAniso);
			cmd.samplerKeys[i] = makeSamplerKey(stage->getWrapMode(), stage->getMinFilter(),
			                                    stage->getMagFilter(), hasMip, effBias, albedoAnisoCap);
			getOrCreateSampler(cmd.samplerKeys[i], stage->getWrapMode(),
			                   stage->getMinFilter(), stage->getMagFilter(),
			                   hasMip, effBias, albedoAnisoCap);
			if(i == 0) {
				bool normHasMip = tex && (tex->getNormalMipLevels() > 1);
				cmd.normalSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                      TextureStage::FilterLinear, normHasMip, 0.f, normalAnisoCap);
				getOrCreateSampler(cmd.normalSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   normHasMip, 0.f, normalAnisoCap);
				bool ormHasMip = tex && (tex->getOrmMipLevels() > 1);
				cmd.ormSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                   TextureStage::FilterLinear, ormHasMip, 0.f, 1.f);
				getOrCreateSampler(cmd.ormSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   ormHasMip, 0.f, 1.f);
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

void SDLGpuRenderer::drawStaticMesh(const GpuMeshOverride & mesh, u32 firstIndex, u32 indexCount,
                                    const glm::mat4 & modelMatrix, const glm::vec4 & colorFactor,
                                    const glm::vec4 & colorTermFlags) {
	if(!m_device || !m_vsMesh || !isInitialized() || mesh.gpuMeshId == 0
	   || mesh.vertices.empty() || indexCount == 0 || firstIndex + indexCount > mesh.indices.size()) {
		return;
	}
	
	auto it = m_persistentMeshes.find(mesh.gpuMeshId);
	if(it == m_persistentMeshes.end()) {
		const u32 vBytes = u32(mesh.vertices.size() * sizeof(GpuMeshVertex));
		const u32 iBytes = u32(mesh.indices.size() * sizeof(u32));
		SDL_GPUBufferCreateInfo vInfo = { };
		vInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
		vInfo.size = vBytes;
		SDL_GPUBuffer * vb = SDL_CreateGPUBuffer(m_device, &vInfo);
		
		SDL_GPUBufferCreateInfo iInfo = { };
		iInfo.usage = SDL_GPU_BUFFERUSAGE_INDEX;
		iInfo.size = iBytes;
		SDL_GPUBuffer * ib = SDL_CreateGPUBuffer(m_device, &iInfo);
		if(!vb || !ib) {
			if(vb) SDL_ReleaseGPUBuffer(m_device, vb);
			if(ib) SDL_ReleaseGPUBuffer(m_device, ib);
			return;
		}
		
		PendingBufferUpload vUp;
		vUp.dstBuf = vb;
		vUp.bytes.resize(vBytes);
		std::memcpy(vUp.bytes.data(), mesh.vertices.data(), vBytes);
		m_pendingBufferUploads.push_back(std::move(vUp));
		
		PendingBufferUpload iUp;
		iUp.dstBuf = ib;
		iUp.bytes.resize(iBytes);
		std::memcpy(iUp.bytes.data(), mesh.indices.data(), iBytes);
		m_pendingBufferUploads.push_back(std::move(iUp));
		
		PersistentGpuMesh pm;
		pm.vb = vb;
		pm.ib = ib;
		pm.vertexCount = u32(mesh.vertices.size());
		pm.indexCount = u32(mesh.indices.size());
		it = m_persistentMeshes.emplace(mesh.gpuMeshId, pm).first;
	}
	
	const PersistentGpuMesh & pm = it->second;
	
	DrawCmd cmd = { };
	cmd.layout = LayoutMesh;
	cmd.topology = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	cmd.fillMode = m_fillMode;
	cmd.state = m_state;
	cmd.inHdr = m_in3DScene && m_postProcessEnabled;
	cmd.viewport = m_viewport;
	cmd.scissor = m_scissor;
	cmd.customVertexBuf = pm.vb;
	cmd.customIndexBuf = pm.ib;
	cmd.vertexByteOffset = 0;
	cmd.firstIndex = firstIndex;
	cmd.indexCount = indexCount;
	cmd.vertexCount = pm.vertexCount;
	cmd.indexed = true;
	
	// Exact O(1) world-space AABB from transforming the 8 local AABB corners (zero CPU vertex unprojection!)
	if(cmd.inHdr) {
		glm::vec3 bmin(std::numeric_limits<float>::max());
		glm::vec3 bmax(std::numeric_limits<float>::lowest());
		for(int c = 0; c < 8; c++) {
			glm::vec4 lp(
				(c & 1) ? mesh.localMax.x : mesh.localMin.x,
				(c & 2) ? mesh.localMax.y : mesh.localMin.y,
				(c & 4) ? mesh.localMax.z : mesh.localMin.z,
				1.f
			);
			glm::vec3 wp = glm::vec3(modelMatrix * lp);
			bmin = glm::min(bmin, wp);
			bmax = glm::max(bmax, wp);
		}
		cmd.hasWorldBounds = true;
		cmd.aabbMin = bmin - glm::vec3(1.f);
		cmd.aabbMax = bmax + glm::vec3(1.f);
	}
	
	cmd.meshVsUniforms.viewProj = m_projection * m_view;
	cmd.meshVsUniforms.view = m_view;
	cmd.meshVsUniforms.model = modelMatrix;
	cmd.meshVsUniforms.colorFactor = colorFactor;
	cmd.meshVsUniforms.colorTermFlags = colorTermFlags;
	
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
	const float albedoAnisoCap = (m_remasterQuality <= 0) ? 4.f : ((m_remasterQuality == 1) ? 8.f : 16.f);
	const float normalAnisoCap = (m_remasterQuality <= 0) ? 1.f : 4.f;
	cmd.normalSamplerKey = 0;
	cmd.ormSamplerKey = 0;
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
				if(tex->isIntensity()) intensityMask |= (1u << i);
				if(tex->isHardwareSrgb()) intensityMask |= (256u << i);
				if(i == 0) {
					if(tex->hasNormalMap()) {
						intensityMask |= 8u;
						if(tex->isBc5Normal()) intensityMask |= 2048u;
					}
					if(tex->hasOrmMap()) intensityMask |= 16u;
					intensityMask |= (u32(tex->getSurfaceKind()) & 7u) << 5u;
				}
			} else {
				colorOps[i] = 0;
				alphaOps[i] = 0;
			}
			bool hasMip = tex && (tex->getMipLevels() > 1);
			float effAniso = std::min(m_maxAnisotropy, albedoAnisoCap);
			float effBias = clampStageLodBias(stage->getMipMapLODBias(), effAniso);
			cmd.samplerKeys[i] = makeSamplerKey(stage->getWrapMode(), stage->getMinFilter(),
			                                    stage->getMagFilter(), hasMip, effBias, albedoAnisoCap);
			getOrCreateSampler(cmd.samplerKeys[i], stage->getWrapMode(),
			                   stage->getMinFilter(), stage->getMagFilter(),
			                   hasMip, effBias, albedoAnisoCap);
			if(i == 0) {
				bool normHasMip = tex && (tex->getNormalMipLevels() > 1);
				cmd.normalSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                      TextureStage::FilterLinear, normHasMip, 0.f, normalAnisoCap);
				getOrCreateSampler(cmd.normalSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   normHasMip, 0.f, normalAnisoCap);
				bool ormHasMip = tex && (tex->getOrmMipLevels() > 1);
				cmd.ormSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                   TextureStage::FilterLinear, ormHasMip, 0.f, 1.f);
				getOrCreateSampler(cmd.ormSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   ormHasMip, 0.f, 1.f);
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

void SDLGpuRenderer::flushPendingBufferUploads(SDL_GPUCommandBuffer * cmdBuf) {
	if(m_pendingBufferUploads.empty() || !m_device || !cmdBuf) {
		return;
	}
	size_t totalBytes = 0;
	for(const PendingBufferUpload & u : m_pendingBufferUploads) {
		totalBytes += (u.bytes.size() + 15u) & ~size_t(15u);
	}
	if(totalBytes == 0) {
		m_pendingBufferUploads.clear();
		return;
	}
	SDL_GPUTransferBufferCreateInfo tbInfo = { };
	tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tbInfo.size = u32(totalBytes);
	SDL_GPUTransferBuffer * tb = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
	if(!tb) {
		m_pendingBufferUploads.clear();
		return;
	}
	u8 * mapped = static_cast<u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, false));
	if(mapped) {
		size_t off = 0;
		for(const PendingBufferUpload & u : m_pendingBufferUploads) {
			std::memcpy(mapped + off, u.bytes.data(), u.bytes.size());
			off += (u.bytes.size() + 15u) & ~size_t(15u);
		}
		SDL_UnmapGPUTransferBuffer(m_device, tb);
		
		SDL_GPUCopyPass * copyPass = SDL_BeginGPUCopyPass(cmdBuf);
		off = 0;
		for(const PendingBufferUpload & u : m_pendingBufferUploads) {
			SDL_GPUTransferBufferLocation src = { tb, u32(off) };
			SDL_GPUBufferRegion dst = { u.dstBuf, 0, u32(u.bytes.size()) };
			SDL_UploadToGPUBuffer(copyPass, &src, &dst, false);
			off += (u.bytes.size() + 15u) & ~size_t(15u);
		}
		SDL_EndGPUCopyPass(copyPass);
	}
	SDL_ReleaseGPUTransferBuffer(m_device, tb);
	m_pendingBufferUploads.clear();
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
	
	// Unproject world AABB for 3D LayoutTL entity shadow casters (enables distance & face culling + shadow slot caching)
	if(cmd.inHdr && layout == LayoutTL && m_state.getDepthWrite() && nvertices > 0) {
		const auto * tv = static_cast<const TexturedVertex *>(vertices);
		if(tv[0].w > 1.05f) {
			glm::vec3 bmin(std::numeric_limits<float>::max());
			glm::vec3 bmax(std::numeric_limits<float>::lowest());
			int validPts = 0;
			const size_t step = std::max<size_t>(1u, nvertices / 64u);
			auto accumPt = [&](size_t idx) {
				const TexturedVertex & v = tv[idx];
				if(v.w <= 1.05f) {
					return;
				}
				glm::vec4 clip(
					cmd.vsUniforms.viewportScale.x * v.p.x + cmd.vsUniforms.viewportScale.z * v.w,
					cmd.vsUniforms.viewportScale.y * v.p.y + cmd.vsUniforms.viewportScale.w * v.w,
					v.p.z,
					v.w
				);
				glm::vec4 wp = s_cachedInvVP * clip;
				if(std::abs(wp.w) > 1e-5f) {
					glm::vec3 p = glm::vec3(wp) / wp.w;
					bmin = glm::min(bmin, p);
					bmax = glm::max(bmax, p);
					validPts++;
				}
			};
			for(size_t vi = 0; vi < nvertices; vi += step) {
				accumPt(vi);
			}
			if((nvertices - 1u) % step != 0) {
				accumPt(nvertices - 1u);
			}
			if(validPts > 0 && bmin.x <= bmax.x) {
				const float pad = (step > 1u) ? 14.f : 1.f;
				cmd.hasWorldBounds = true;
				cmd.aabbMin = bmin - glm::vec3(pad);
				cmd.aabbMax = bmax + glm::vec3(pad);
			}
		}
	}
	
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
	
	const float albedoAnisoCap = (m_remasterQuality <= 0) ? 4.f : ((m_remasterQuality == 1) ? 8.f : 16.f);
	const float normalAnisoCap = (m_remasterQuality <= 0) ? 1.f : 4.f;
	cmd.normalSamplerKey = 0;
	cmd.ormSamplerKey = 0;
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
						if(tex->isBc5Normal()) {
							intensityMask |= 2048u;
						}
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
			float effAniso = std::min(m_maxAnisotropy, albedoAnisoCap);
			float effBias = clampStageLodBias(stage->getMipMapLODBias(), effAniso);
			cmd.samplerKeys[i] = makeSamplerKey(stage->getWrapMode(), stage->getMinFilter(),
			                                    stage->getMagFilter(), hasMip, effBias, albedoAnisoCap);
			getOrCreateSampler(cmd.samplerKeys[i], stage->getWrapMode(),
			                   stage->getMinFilter(), stage->getMagFilter(),
			                   hasMip, effBias, albedoAnisoCap);
			if(i == 0) {
				bool normHasMip = tex && (tex->getNormalMipLevels() > 1);
				cmd.normalSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                      TextureStage::FilterLinear, normHasMip, 0.f, normalAnisoCap);
				getOrCreateSampler(cmd.normalSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   normHasMip, 0.f, normalAnisoCap);
				bool ormHasMip = tex && (tex->getOrmMipLevels() > 1);
				cmd.ormSamplerKey = makeSamplerKey(stage->getWrapMode(), TextureStage::FilterLinear,
				                                   TextureStage::FilterLinear, ormHasMip, 0.f, 1.f);
				getOrCreateSampler(cmd.ormSamplerKey, stage->getWrapMode(),
				                   TextureStage::FilterLinear, TextureStage::FilterLinear,
				                   ormHasMip, 0.f, 1.f);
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
	const bool wantAlphaCutout = state.getAlphaCutout();
	// Pack pipeline key into u64 (bit 25 distinguishes discard vs pure Early-Z opaque fragment shader!)
	u64 key = u64(layout)
	        | (u64(topology) << 3)
	        | (u64(fillMode == FillWireframe ? 1 : 0) << 6)
	        | (u64(state.getCull() ? 1 : 0) << 7)
	        | (u64(state.getDepthTest() ? 1 : 0) << 8)
	        | (u64(state.getDepthWrite() ? 1 : 0) << 9)
	        | (u64(state.getDepthOffset() & 0x1Fu) << 10)
	        | (u64(state.getBlendSrc()) << 16)
	        | (u64(state.getBlendDst()) << 20)
	        | (u64(inHdr ? 1 : 0) << 24)
	        | (u64(wantAlphaCutout ? 1 : 0) << 25);
	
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
		case LayoutMesh:
			vs = m_vsMesh;
			vbDesc.pitch = sizeof(GpuMeshVertex);
			attrs[0] = { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(GpuMeshVertex, pos)) };
			attrs[1] = { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, Uint32(offsetof(GpuMeshVertex, norm)) };
			attrs[2] = { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, Uint32(offsetof(GpuMeshVertex, uv)) };
			numAttrs = 3;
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
	info.fragment_shader = (wantAlphaCutout || !m_fsLegacyOpaque) ? m_fsLegacy : m_fsLegacyOpaque;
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
	info.target_info.depth_stencil_format = inHdr ? m_depthFormat : m_uiDepthFormat;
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
	
	// Before the first rendered frame of a level, wait for background loader workers so frame 1 has 100% of textures
	if(!m_hasRenderedOffscreen) {
		waitForAllAsyncTextureJobs();
	}
	
	constexpr size_t kMaxPersistentTransferBytes = 32u * 1024u * 1024u;
	constexpr size_t kGameplayStreamingBudgetBytes = 16u * 1024u * 1024u;
	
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
	
	std::vector<SDLGpuTexture *> readyList;
	std::vector<SDLGpuTexture *> deferred;
	readyList.reserve(m_pendingTextureUploads.size());
	
	for(SDLGpuTexture * tex : m_pendingTextureUploads) {
		if(!tex || !tex->isPendingUpload()) {
			continue;
		}
		if(!tex->adoptFinishedAsyncJob()) {
			deferred.push_back(tex);
			continue;
		}
		readyList.push_back(tex);
	}
	
	if(readyList.empty()) {
		m_pendingTextureUploads = std::move(deferred);
		return;
	}
	
	if(!m_texUploadTransferBuf || m_texUploadTransferCapacity != kMaxPersistentTransferBytes) {
		if(m_texUploadTransferBuf) {
			SDL_ReleaseGPUTransferBuffer(m_device, m_texUploadTransferBuf);
			m_texUploadTransferBuf = nullptr;
		}
		SDL_GPUTransferBufferCreateInfo tbInfo = { };
		tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tbInfo.size = u32(kMaxPersistentTransferBytes);
		m_texUploadTransferBuf = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
		m_texUploadTransferCapacity = m_texUploadTransferBuf ? u32(kMaxPersistentTransferBytes) : 0u;
	}
	if(!m_texUploadTransferBuf) {
		m_pendingTextureUploads = std::move(deferred);
		return;
	}
	
	auto uploadBatchOnCmd = [&](SDL_GPUCommandBuffer * targetCmd, const std::vector<SDLGpuTexture *> & batch,
	                            size_t batchBytes, bool cycleBuffer) {
		if(batch.empty() || batchBytes == 0) {
			for(SDLGpuTexture * tex : batch) {
				tex->markGpuReady();
				tex->clearPendingUpload();
				tex->releaseStagingRgba();
			}
			return;
		}
		
		SDL_GPUTransferBuffer * tb = m_texUploadTransferBuf;
		bool temporaryTb = false;
		if(batchBytes > kMaxPersistentTransferBytes) {
			SDL_GPUTransferBufferCreateInfo oneInfo = { };
			oneInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
			oneInfo.size = u32(batchBytes);
			tb = SDL_CreateGPUTransferBuffer(m_device, &oneInfo);
			if(!tb) {
				return;
			}
			temporaryTb = true;
			cycleBuffer = false;
		}
		
		u8 * mapped = static_cast<u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, cycleBuffer));
		if(!mapped) {
			if(temporaryTb) {
				SDL_ReleaseGPUTransferBuffer(m_device, tb);
			}
			return;
		}
		
		struct MipUpload {
			SDL_GPUTexture * handle;
			u32 mipLevel;
			u32 w;
			u32 h;
			u32 offset;
		};
		std::vector<MipUpload> mipUploads;
		std::vector<SDL_GPUTexture *> needGpuMipgen;
		mipUploads.reserve(batch.size() * 8);
		
		size_t cursor = 0;
		auto stagePlane = [&](SDL_GPUTexture * handle, u32 w, u32 h, u32 totalMips, bool prebaked,
		                      const std::vector<u8> & bytes, const std::vector<GpuPreparedMip> & mips) {
			if(!handle || bytes.empty() || w == 0 || h == 0) {
				return;
			}
			cursor = (cursor + 15u) & ~size_t(15u);
			const u32 baseOffset = u32(cursor);
			std::memcpy(mapped + cursor, bytes.data(), bytes.size());
			cursor += bytes.size();
			
			if(prebaked && !mips.empty()) {
				for(u32 m = 0; m < u32(mips.size()); m++) {
					mipUploads.push_back({ handle, m, mips[m].width, mips[m].height, baseOffset + mips[m].byteOffset });
				}
			} else {
				mipUploads.push_back({ handle, 0u, w, h, baseOffset });
				if(totalMips > 1u) {
					needGpuMipgen.push_back(handle);
				}
			}
		};
		
		for(SDLGpuTexture * tex : batch) {
			stagePlane(tex->getHandle(), u32(tex->getStoredSize().x), u32(tex->getStoredSize().y),
			           tex->getMipLevels(), tex->hasPrebakedMips(), tex->getStagingRgba(), tex->getStagingMips());
			stagePlane(tex->getNormalHandle(), u32(tex->getNormalSize().x), u32(tex->getNormalSize().y),
			           tex->getNormalMipLevels(), tex->hasNormalPrebakedMips(), tex->getNormalStagingRgba(), tex->getNormalStagingMips());
			stagePlane(tex->getOrmHandle(), u32(tex->getOrmSize().x), u32(tex->getOrmSize().y),
			           tex->getOrmMipLevels(), tex->hasOrmPrebakedMips(), tex->getOrmStagingRgba(), tex->getOrmStagingMips());
		}
		SDL_UnmapGPUTransferBuffer(m_device, tb);
		
		SDL_GPUCopyPass * copyPass = SDL_BeginGPUCopyPass(targetCmd);
		for(const MipUpload & e : mipUploads) {
			SDL_GPUTextureTransferInfo src = { };
			src.transfer_buffer = tb;
			src.offset = e.offset;
			SDL_GPUTextureRegion dst = { };
			dst.texture = e.handle;
			dst.mip_level = e.mipLevel;
			dst.w = e.w;
			dst.h = e.h;
			dst.d = 1;
			SDL_UploadToGPUTexture(copyPass, &src, &dst, false);
		}
		SDL_EndGPUCopyPass(copyPass);
		
		for(SDL_GPUTexture * h : needGpuMipgen) {
			SDL_GenerateMipmapsForGPUTexture(targetCmd, h);
		}
		if(temporaryTb) {
			SDL_ReleaseGPUTransferBuffer(m_device, tb);
		}
		for(SDLGpuTexture * tex : batch) {
			tex->markGpuReady();
			tex->clearPendingUpload();
			tex->releaseStagingRgba();
		}
	};
	
	if(!m_hasRenderedOffscreen) {
		// Level-load burst: upload in <= 32 MB fence-synced chunks reusing ONE 32 MB transfer buffer (zero 1.3 GB leak!)
		std::vector<SDLGpuTexture *> chunk;
		size_t chunkBytes = 0;
		for(size_t idx = 0; idx < readyList.size(); idx++) {
			SDLGpuTexture * tex = readyList[idx];
			const size_t nextBytes = calcTexBytes(tex, chunkBytes);
			if(!chunk.empty() && nextBytes > kMaxPersistentTransferBytes) {
				SDL_GPUCommandBuffer * subCmd = SDL_AcquireGPUCommandBuffer(m_device);
				if(subCmd) {
					uploadBatchOnCmd(subCmd, chunk, chunkBytes, false);
					SDL_GPUFence * fence = SDL_SubmitGPUCommandBufferAndAcquireFence(subCmd);
					if(fence) {
						SDL_WaitForGPUFences(m_device, true, &fence, 1);
						SDL_ReleaseGPUFence(m_device, fence);
					}
				}
				chunk.clear();
				chunkBytes = 0;
			}
			chunkBytes = calcTexBytes(tex, chunkBytes);
			chunk.push_back(tex);
		}
		if(!chunk.empty()) {
			uploadBatchOnCmd(cmdBuf, chunk, chunkBytes, true);
		}
		m_pendingTextureUploads = std::move(deferred);
		return;
	}
	
	// Active gameplay streaming: <= 16 MB/frame budget, never expanding m_texUploadTransferBuf beyond 32 MB
	std::vector<SDLGpuTexture *> batch;
	size_t batchBytes = 0;
	for(SDLGpuTexture * tex : readyList) {
		const size_t nextBytes = calcTexBytes(tex, batchBytes);
		if(batch.empty() || (nextBytes <= kGameplayStreamingBudgetBytes && nextBytes <= kMaxPersistentTransferBytes)) {
			batchBytes = nextBytes;
			batch.push_back(tex);
		} else {
			deferred.push_back(tex);
		}
	}
	uploadBatchOnCmd(cmdBuf, batch, batchBytes, true);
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
	const u64 nowTicksMs = SDL_GetTicks();
	float timeSec = float(nowTicksMs) * 0.001f;
	m_lightUniforms.envTime = glm::vec4(timeSec, 1.f, 1.f, 2.0f);
	m_lightUniforms.envSkyColor = glm::vec4(m_smoothedEnvSky, m_postProcessEnabled ? 1.f : 0.f);
	m_lightUniforms.envHorizonColor = glm::vec4(m_smoothedEnvHorizon, 0.f);
	m_lightUniforms.envGroundColor = glm::vec4(m_smoothedEnvGround, 0.f);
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
	
	const int maxShadowSlots = (m_remasterQuality <= 0) ? 2 : 4;
	if(m_depthSampleable && !cands.empty()) {
		std::vector<u32> order(cands.size());
		for(u32 i = 0; i < u32(cands.size()); i++) {
			order[i] = i;
		}
		std::sort(order.begin(), order.end(),
		          [&](u32 a, u32 b) { return cands[a].shadowScore < cands[b].shadowScore; });
		
		for(u32 idx : order) {
			if(shadowSlotsUsed >= maxShadowSlots) {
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
	glm::vec3 skyAcc(0.f), horAcc(0.f), grdAcc(0.f);
	float skyW = 0.f, horW = 0.f, grdW = 0.f;
	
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
		m_lightUniforms.lights[count].colorSrgb = glm::vec4(std::max(0.f, l->rgb.r),
		                                                    std::max(0.f, l->rgb.g),
		                                                    std::max(0.f, l->rgb.b),
		                                                    0.f);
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
		
		// Accumulate 3-zone hemispherical room radiance (Note: in Arx world coordinates, -Y is UP, +Y is DOWN!)
		Vec3f rel = l->pos - camPos;
		float dist = std::sqrt(glm::dot(rel, rel));
		float probeRange = std::max(l->fallend * 1.55f, 260.f);
		if(dist < probeRange) {
			float prox = 1.f - dist / probeRange;
			float w = prox * prox * std::clamp(l->intensity, 0.f, 2.2f);
			float upDir = (dist > 1e-2f) ? std::clamp(-rel.y / dist, -1.f, 1.f) : 0.25f;
			float wS = w * std::clamp(0.45f + 0.55f * upDir, 0.12f, 1.0f);
			float wH = w * (1.0f - 0.50f * std::abs(upDir));
			float wG = w * std::clamp(0.35f - 0.35f * upDir, 0.14f, 0.72f);
			skyAcc += col * wS; skyW += wS;
			horAcc += col * wH; horW += wH;
			grdAcc += col * wG; grdW += wG;
		}
		
		count++;
	}
	m_lightUniforms.cameraPosAndCount.w = float(count);
	
	// Build normalized 3-color room reflection probe (ceiling / corridor walls / floor bounce) + level atmosphere
	glm::vec3 fogLin(
		srgbChannelToLinear(float(m_fogColor.r) * (1.f / 255.f)),
		srgbChannelToLinear(float(m_fogColor.g) * (1.f / 255.f)),
		srgbChannelToLinear(float(m_fogColor.b) * (1.f / 255.f))
	);
	glm::vec3 targetSky = glm::vec3(0.024f, 0.028f, 0.036f) + fogLin * 0.45f
	                    + (skyAcc / (0.80f + skyW * 0.85f)) * 0.48f;
	glm::vec3 targetHor = glm::vec3(0.020f, 0.022f, 0.026f) + fogLin * 0.52f
	                    + (horAcc / (0.80f + horW * 0.85f)) * 0.52f;
	glm::vec3 targetGrd = glm::vec3(0.010f, 0.010f, 0.012f) + fogLin * 0.25f
	                    + (grdAcc / (0.95f + grdW * 0.95f)) * 0.22f + targetHor * 0.15f;
	
	const float dtSec = (m_prevEnvTicksMs > 0 && nowTicksMs > m_prevEnvTicksMs)
	                    ? std::min(0.25f, float(nowTicksMs - m_prevEnvTicksMs) * 0.001f)
	                    : 0.016f;
	m_prevEnvTicksMs = nowTicksMs;
	const bool camTeleported = !m_envProbeInitialized || (glm::distance(camPos, m_prevEnvCamPos) > 380.f);
	m_prevEnvCamPos = camPos;
	const float alpha = camTeleported ? 1.f : std::clamp(dtSec * 4.8f, 0.03f, 1.f);
	m_smoothedEnvSky = glm::mix(m_smoothedEnvSky, targetSky, alpha);
	m_smoothedEnvHorizon = glm::mix(m_smoothedEnvHorizon, targetHor, alpha);
	m_smoothedEnvGround = glm::mix(m_smoothedEnvGround, targetGrd, alpha);
	m_envProbeInitialized = true;
	
	m_lightUniforms.envSkyColor = glm::vec4(m_smoothedEnvSky, 1.f);
	m_lightUniforms.envHorizonColor = glm::vec4(m_smoothedEnvHorizon, 0.f);
	m_lightUniforms.envGroundColor = glm::vec4(m_smoothedEnvGround, 0.f);
}

void SDLGpuRenderer::renderShadowAtlas(SDL_GPUCommandBuffer * cmdBuf) {
	if(!m_shadowAtlas || !m_pipeShadowOpaqueSMY[0] || !m_pipeShadowOpaqueTL[0]) {
		return;
	}
	bool anyShadow = false;
	for(int s = 0; s < 4; s++) {
		if(m_lightUniforms.shadowFarEn[s].y > 0.5f) {
			anyShadow = true;
			break;
		} else {
			m_shadowSlotCache[s].valid = false;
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
	
	// Per-slot caster culling + static/dynamic AABB dirty-hash check so stationary torches render 0 faces!
	std::vector<u32> slotCasters[4];
	u64 slotHashes[4] = { 0, 0, 0, 0 };
	bool slotDirty[4] = { false, false, false, false };
	int dirtyCount = 0;
	int activeSlotCount = 0;
	
	auto mixHash = [](u64 h, s32 v) -> u64 {
		h ^= u64(u32(v));
		return h * 1099511628211ull;
	};
	
	for(int slot = 0; slot < 4; slot++) {
		if(m_lightUniforms.shadowFarEn[slot].y < 0.5f) {
			continue;
		}
		activeSlotCount++;
		glm::vec3 lightPos = glm::vec3(m_lightUniforms.shadowPosNear[slot]);
		float zFar = m_lightUniforms.shadowFarEn[slot].x;
		float zFar2 = zFar * zFar;
		
		u64 h = 14695981039346656037ull;
		slotCasters[slot].reserve(casters.size() / 2 + 8);
		for(u32 idx : casters) {
			const DrawCmd & d = m_draws[idx];
			if(d.hasWorldBounds) {
				glm::vec3 clamped = glm::clamp(lightPos, d.aabbMin, d.aabbMax);
				glm::vec3 diff = clamped - lightPos;
				if(glm::dot(diff, diff) > zFar2) {
					continue;
				}
				const float q = (d.layout == LayoutTL) ? 0.5f : 1.0f;
				h = mixHash(h, s32(d.layout));
				h = mixHash(h, s32(std::lround(d.aabbMin.x * q)));
				h = mixHash(h, s32(std::lround(d.aabbMin.y * q)));
				h = mixHash(h, s32(std::lround(d.aabbMin.z * q)));
				h = mixHash(h, s32(std::lround(d.aabbMax.x * q)));
				h = mixHash(h, s32(std::lround(d.aabbMax.y * q)));
				h = mixHash(h, s32(std::lround(d.aabbMax.z * q)));
			} else {
				// Unbounded fallback caster forces update
				h = mixHash(h, s32(m_frameCounter));
			}
			slotCasters[slot].push_back(idx);
		}
		slotHashes[slot] = h;
		
		const ShadowSlotCache & prev = m_shadowSlotCache[slot];
		const bool lightMoved = !prev.valid || !m_shadowAtlasValid
		                        || (glm::distance(lightPos, prev.lightPos) > 0.45f)
		                        || (std::abs(zFar - prev.zFar) > 0.5f);
		const bool castersChanged = (h != prev.dynCasterHash);
		bool wantRefresh = lightMoved || castersChanged;
		// In Cool Laptop preset, distant secondary shadow slots 2..3 refresh dynamic casters on alternating frames
		if(wantRefresh && !lightMoved && m_remasterQuality == 1 && slot >= 2
		   && ((m_frameCounter & 1u) != (u32(slot) & 1u))) {
			wantRefresh = false;
		}
		if(wantRefresh) {
			slotDirty[slot] = true;
			dirtyCount++;
		}
	}
	
	if(dirtyCount == 0 && m_shadowAtlasValid) {
		return;
	}
	
	const bool fullClear = !m_shadowAtlasValid || (dirtyCount >= activeSlotCount && activeSlotCount == 4) || !m_pipeShadowClear;
	
	SDL_GPUDepthStencilTargetInfo depthInfo = { };
	depthInfo.texture = m_shadowAtlas;
	depthInfo.clear_depth = 1.f;
	depthInfo.load_op = fullClear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
	depthInfo.store_op = SDL_GPU_STOREOP_STORE;
	depthInfo.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
	depthInfo.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	
	SDL_GPURenderPass * shadowPass = SDL_BeginGPURenderPass(cmdBuf, nullptr, 0, &depthInfo);
	if(!shadowPass) {
		return;
	}
	
	if(!fullClear && m_pipeShadowClear) {
		SDL_BindGPUGraphicsPipeline(shadowPass, m_pipeShadowClear);
		for(int slot = 0; slot < 4; slot++) {
			if(!slotDirty[slot]) {
				continue;
			}
			SDL_GPUViewport cvp = { 0.f, float(slot * 512), 3072.f, 512.f, 1.f, 1.f };
			SDL_SetGPUViewport(shadowPass, &cvp);
			SDL_Rect csc = { 0, slot * 512, 3072, 512 };
			SDL_SetGPUScissor(shadowPass, &csc);
			SDL_DrawGPUPrimitives(shadowPass, 3, 1, 0, 0);
		}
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
	SDL_GPUBuffer * boundShadowIb = nullptr;
	float boundAlphaThresh = -999.f;
	if(m_indexGpuBuf) {
		SDL_GPUBufferBinding ib = { m_indexGpuBuf, 0 };
		SDL_BindGPUIndexBuffer(shadowPass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
		boundShadowIb = m_indexGpuBuf;
	}
	
	for(int slot = 0; slot < 4; slot++) {
		if(m_lightUniforms.shadowFarEn[slot].y < 0.5f) {
			continue;
		}
		if(!fullClear && !slotDirty[slot]) {
			continue;
		}
		glm::vec3 lightPos = glm::vec3(m_lightUniforms.shadowPosNear[slot]);
		float zNear = m_lightUniforms.shadowPosNear[slot].w;
		float zFar = m_lightUniforms.shadowFarEn[slot].x;
		
		m_shadowSlotCache[slot].lightPos = lightPos;
		m_shadowSlotCache[slot].zFar = zFar;
		m_shadowSlotCache[slot].dynCasterHash = slotHashes[slot];
		m_shadowSlotCache[slot].valid = true;
		
		const std::vector<u32> & lightCasters = slotCasters[slot];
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
				
				bool isIntensity0 = (d.fsUniforms.stageColorOps.w & 1u) != 0u;
				float alphaThresh = (!isIntensity0 && d.fsUniforms.fogParams.z >= 0.f
				                     && d.textures[0] && d.textures[0]->getHandle() && d.textures[0]->isGpuReady())
				                    ? d.fsUniforms.fogParams.z
				                    : -1.f;
				const bool isCutout = (alphaThresh >= 0.f);
				const int cullIdx = d.state.getCull() ? 1 : 0;
				
				SDL_GPUGraphicsPipeline * pipe = nullptr;
				if(isCutout) {
					switch(d.layout) {
						case LayoutSMY:  pipe = m_pipeShadowCutoutSMY; break;
						case LayoutSMY3: pipe = m_pipeShadowCutoutSMY3; break;
						case LayoutTL:   pipe = m_pipeShadowCutoutTL; break;
						case LayoutMesh: pipe = m_pipeShadowCutoutMesh; break;
					}
				} else {
					switch(d.layout) {
						case LayoutSMY:  pipe = m_pipeShadowOpaqueSMY[cullIdx]; break;
						case LayoutSMY3: pipe = m_pipeShadowOpaqueSMY3[cullIdx]; break;
						case LayoutTL:   pipe = m_pipeShadowOpaqueTL[cullIdx]; break;
						case LayoutMesh: pipe = m_pipeShadowOpaqueMesh[cullIdx]; break;
					}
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
				
				if(isCutout) {
					SDL_GPUTexture * shadowTex = d.textures[0]->getHandle();
					if(shadowTex != boundShadowTex) {
						SDL_GPUSampler * smp = m_postNearestSampler;
						auto sit = m_samplers.find(d.samplerKeys[0]);
						if(sit != m_samplers.end()) {
							smp = sit->second;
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
				}
				
				if(d.layout == LayoutMesh) {
					ShadowMeshVsUniforms smu = { faceVP, d.meshVsUniforms.model };
					SDL_PushGPUVertexUniformData(cmdBuf, 0, &smu, sizeof(ShadowMeshVsUniforms));
				} else {
					ShadowVsUniforms su = { };
					su.lightViewProj = faceVP;
					su.invCameraViewProj = d.vsUniforms.invViewProj;
					su.viewportScale = d.vsUniforms.viewportScale;
					SDL_PushGPUVertexUniformData(cmdBuf, 0, &su, sizeof(ShadowVsUniforms));
				}
				
				SDL_GPUBuffer * activeVb = d.customVertexBuf ? d.customVertexBuf : m_vertexGpuBuf;
				SDL_GPUBufferBinding vb = { activeVb, d.vertexByteOffset };
				SDL_BindGPUVertexBuffers(shadowPass, 0, &vb, 1);
				
				if(d.indexed) {
					SDL_GPUBuffer * activeIb = d.customIndexBuf ? d.customIndexBuf : m_indexGpuBuf;
					if(activeIb && activeIb != boundShadowIb) {
						SDL_GPUBufferBinding ib = { activeIb, 0 };
						SDL_BindGPUIndexBuffer(shadowPass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
						boundShadowIb = activeIb;
					}
					SDL_DrawGPUIndexedPrimitives(shadowPass, d.indexCount, 1, d.firstIndex, 0, 0);
				} else {
					SDL_DrawGPUPrimitives(shadowPass, d.vertexCount, 1, 0, 0);
				}
			}
		}
	}
	
	SDL_EndGPURenderPass(shadowPass);
	m_shadowAtlasValid = true;
}

void SDLGpuRenderer::runPostProcessPreComposite(SDL_GPUCommandBuffer * cmdBuf,
                                                SDL_GPUTexture * & outAoTex,
                                                SDL_GPUTexture * & outBloomNear,
                                                SDL_GPUTexture * & outBloomWide,
                                                SDL_GPUTexture * & outVolTex,
                                                float & outBloomStr, float & outVolStr) {
	outAoTex = m_dummyWhiteTex;
	outBloomNear = m_dummyWhiteTex;
	outBloomWide = m_dummyWhiteTex;
	outVolTex = m_dummyWhiteTex;
	outBloomStr = 0.f;
	outVolStr = 0.f;
	if(!m_hdrTarget || !m_pipeTonemap) {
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
	
	// 1. GTAO / SSAO + Screen-Space Contact Shadows + separable 5-tap bilateral blur (half-res; skipped in Eco preset)
	if(m_remasterQuality >= 1 && m_depthSampleable && m_depthTarget
	   && m_aoTarget && m_aoBlurTemp && m_pipeGtao && m_pipeAoBlur) {
		GtaoUniforms gtaoU = { };
		gtaoU.invProj = glm::inverse(m_sceneProjection);
		gtaoU.proj = m_sceneProjection;
		gtaoU.texelAndParams = glm::vec4(1.f / float(m_halfWidth), 1.f / float(m_halfHeight), 52.f, 0.95f);
		gtaoU.projParams = glm::vec4(m_sceneProjection[0][0], -m_sceneProjection[1][1], 1.5f, 52.f);
		
		// Pick the dominant nearby dungeon light (preferring dynamic torches/flames) for Screen-Space Contact Shadows
		const int lightCount = std::min(int(m_lightUniforms.cameraPosAndCount.w + 0.5f), 32);
		const glm::vec3 camPos = glm::vec3(m_lightUniforms.cameraPosAndCount);
		float bestScore = 0.f;
		glm::vec4 bestLightView(0.f);
		for(int i = 0; i < lightCount; ++i) {
			const glm::vec4 pr = m_lightUniforms.lights[i].posRadius;
			const float radius = pr.w;
			if(radius <= 10.f) {
				continue;
			}
			const glm::vec3 lpos(pr);
			const float dist = glm::length(lpos - camPos);
			if(dist > radius + 650.f) {
				continue;
			}
			const float intensity = std::max(m_lightUniforms.lights[i].colorInt.w, 0.1f);
			const bool isDyn = (m_lightUniforms.lights[i].meta.y > 0.5f);
			const float score = (intensity * (isDyn ? 1.8f : 1.0f)) / (dist + 80.f);
			if(score > bestScore) {
				bestScore = score;
				const glm::vec4 vpos = m_sceneView * glm::vec4(lpos, 1.f);
				bestLightView = glm::vec4(vpos.x, vpos.y, vpos.z, radius);
			}
		}
		gtaoU.contactLightView = bestLightView;
		const float csSteps = (m_remasterQuality >= 2) ? 10.f : 8.f;
		gtaoU.contactParams = glm::vec4(24.f, 14.f, 0.48f, csSteps);
		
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
		outAoTex = m_aoTarget;
	}
	
	// 2. Shadow-Aware Volumetric Fog & Torchlight God-Rays (quarter-res; skipped in Eco preset)
	if(m_remasterQuality >= 1 && m_depthSampleable && m_depthTarget
	   && m_volTarget && m_volBlurTemp && m_pipeVolumetric && m_pipeVolBlur) {
		Color4f fogCf(m_fogColor);
		VolumetricUniforms volU = { };
		volU.invViewProj = glm::inverse(m_sceneProjection * m_sceneView);
		volU.cameraPosAndCount = m_lightUniforms.cameraPosAndCount;
		volU.volParams = glm::vec4(0.42f, 0.000035f, 0.45f, 520.f);
		for(int s = 0; s < 4; s++) {
			volU.shadowPosNear[s] = m_lightUniforms.shadowPosNear[s];
			volU.shadowFarEn[s] = m_lightUniforms.shadowFarEn[s];
		}
		const float volSteps = (m_remasterQuality >= 2) ? 12.f : 8.f;
		volU.screenAndAmbient = glm::vec4(float(m_quarterWidth), float(m_quarterHeight),
		                                  volSteps, m_sceneHadFog ? 0.14f : 0.f);
		volU.levelFogColor = glm::vec4(srgbChannelToLinear(fogCf.r),
		                               srgbChannelToLinear(fogCf.g),
		                               srgbChannelToLinear(fogCf.b), 0.f);
		std::memcpy(volU.lights, m_lightUniforms.lights, sizeof(volU.lights));
		
		SDL_GPUTexture * shadowTex = m_shadowAtlas ? m_shadowAtlas : (m_dummyShadowDepthTex ? m_dummyShadowDepthTex : m_dummyWhiteTex);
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
		runFullscreenPass(m_volTarget, m_quarterWidth, m_quarterHeight, m_pipeVolBlur, vBlurVBind, 2, &vBlurV, sizeof(vBlurV));
		
		outVolTex = m_volTarget;
		outVolStr = 1.0f;
	}
	
	// 3. Hardware-Bilinear 5-tap Dual-Scale HDR Bloom (3 passes in Eco, 5 passes in Balanced/Ultra vs old 7 passes)
	if(m_bloomNearA && m_bloomNearB && m_pipeBloomPrefilter && m_pipeBloomBlur) {
		PostVec4Uniform preU = { glm::vec4(1.f / float(m_sceneWidth), 1.f / float(m_sceneHeight), 1.35f, 0.24f) };
		SDL_GPUTextureSamplerBinding preBind[1] = { { m_hdrTarget, m_postLinearSampler } };
		runFullscreenPass(m_bloomNearA, m_halfWidth, m_halfHeight, m_pipeBloomPrefilter, preBind, 1, &preU, sizeof(preU));
		
		PostVec4Uniform nearH = { glm::vec4(1.25f / float(m_halfWidth), 0.f, 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding nearHBind[1] = { { m_bloomNearA, m_postLinearSampler } };
		runFullscreenPass(m_bloomNearB, m_halfWidth, m_halfHeight, m_pipeBloomBlur, nearHBind, 1, &nearH, sizeof(nearH));
		
		PostVec4Uniform nearV = { glm::vec4(0.f, 1.25f / float(m_halfHeight), 0.f, 0.f) };
		SDL_GPUTextureSamplerBinding nearVBind[1] = { { m_bloomNearB, m_postLinearSampler } };
		runFullscreenPass(m_bloomNearA, m_halfWidth, m_halfHeight, m_pipeBloomBlur, nearVBind, 1, &nearV, sizeof(nearV));
		
		outBloomNear = m_bloomNearA;
		if(m_remasterQuality >= 1 && m_bloomWideA && m_bloomWideB) {
			PostVec4Uniform wideH = { glm::vec4(2.0f / float(m_quarterWidth), 0.f, 0.f, 0.f) };
			SDL_GPUTextureSamplerBinding wideHBind[1] = { { m_bloomNearA, m_postLinearSampler } };
			runFullscreenPass(m_bloomWideB, m_quarterWidth, m_quarterHeight, m_pipeBloomBlur, wideHBind, 1, &wideH, sizeof(wideH));
			
			PostVec4Uniform wideV = { glm::vec4(0.f, 2.0f / float(m_quarterHeight), 0.f, 0.f) };
			SDL_GPUTextureSamplerBinding wideVBind[1] = { { m_bloomWideB, m_postLinearSampler } };
			runFullscreenPass(m_bloomWideA, m_quarterWidth, m_quarterHeight, m_pipeBloomBlur, wideVBind, 1, &wideV, sizeof(wideV));
			outBloomWide = m_bloomWideA;
		} else {
			outBloomWide = m_bloomNearA;
		}
		outBloomStr = 0.22f;
	}
}

void SDLGpuRenderer::drawTonemapInPass(SDL_GPUCommandBuffer * cmdBuf, SDL_GPURenderPass * pass, u32 width, u32 height,
                                       SDL_GPUTexture * aoTex, SDL_GPUTexture * bloomNear,
                                       SDL_GPUTexture * bloomWide, SDL_GPUTexture * volTex,
                                       float bloomStr, float volStr) {
	if(!pass || !m_hdrTarget || !m_pipeTonemap) {
		return;
	}
	const bool subNative = (m_sceneWidth < width || m_sceneHeight < height);
	const float casSharpness = subNative ? 0.65f : 0.18f;
	const float modeFlag = 1.0f + casSharpness;
	const bool enableEdgeAA = config.video.antialiasing && (m_sceneHadAntialiasing || m_postProcessEnabled);
	const float invSceneW = 1.f / float(std::max<u32>(1u, m_sceneWidth));
	const float invSceneH = 1.f / float(std::max<u32>(1u, m_sceneHeight));
	TonemapUniforms tmU = { };
	tmU.params = glm::vec4(1.04f, bloomStr, (aoTex != m_dummyWhiteTex) ? 0.38f : 0.f, m_gamma);
	tmU.screenSize = glm::vec4(float(width), float(height), modeFlag, volStr);
	tmU.aaParams = glm::vec4(enableEdgeAA ? 1.f : 0.f, casSharpness, invSceneW, invSceneH);
	SDL_GPUTexture * depthTex = (m_depthSampleable && m_depthTarget) ? m_depthTarget : m_dummyWhiteTex;
	SDL_GPUTextureSamplerBinding tmBind[6] = {
		{ m_hdrTarget, m_postLinearSampler },
		{ aoTex, m_postLinearSampler },
		{ bloomNear, m_postLinearSampler },
		{ bloomWide, m_postLinearSampler },
		{ volTex, m_postLinearSampler },
		{ depthTex, m_postNearestSampler }
	};
	SDL_BindGPUGraphicsPipeline(pass, m_pipeTonemap);
	SDL_GPUViewport vp = { 0.f, 0.f, float(width), float(height), 0.f, 1.f };
	SDL_SetGPUViewport(pass, &vp);
	SDL_Rect sc = { 0, 0, int(width), int(height) };
	SDL_SetGPUScissor(pass, &sc);
	SDL_PushGPUFragmentUniformData(cmdBuf, 0, &tmU, sizeof(tmU));
	SDL_BindGPUFragmentSamplers(pass, 0, tmBind, 6);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
}

void SDLGpuRenderer::flushFrameToTarget(SDL_GPUCommandBuffer * cmdBuf, SDL_GPUTexture * outputColorTex,
                                        u32 width, u32 height) {
	ensureRenderTargets(width, height);
	if(!outputColorTex || !m_uiDepthTarget || (m_postProcessEnabled && !m_depthTarget)) {
		resetFrameState();
		return;
	}
	m_frameCounter++;
	
	// 1. Copy pass: upload ready textures + persistent static buffers + frame dynamic vertex/index buffers
	flushPendingTextureUploads(cmdBuf);
	flushPendingBufferUploads(cmdBuf);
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
	
	// 1b. Render omnidirectional 6-face shadow atlas (dirty slots only!)
	renderShadowAtlas(cmdBuf);
	
	// 2. Render passes: 3D HDR scene at (m_sceneWidth x m_sceneHeight), then ONE unified Tonemap + 2D HUD pass
	// directly into outputColorTex (swapchainTex) at native Retina (width x height) with memoryless UI depth!
	SDL_GPURenderPass * pass = nullptr;
	bool passIsHdr = false;
	bool outputInitialized = false;
	bool hdrInitialized = false;
	bool sceneDepthInitialized = false;
	bool uiDepthInitialized = false;
	
	auto beginPass = [&](bool targetHdr, bool clearC, SDL_FColor cc, bool dontCareC, bool clearD, float cd) {
		if(pass) {
			SDL_EndGPURenderPass(pass);
			pass = nullptr;
		}
		bool useHdr = targetHdr && (m_hdrTarget != nullptr);
		SDL_GPUTexture * activeColor = useHdr ? m_hdrTarget : outputColorTex;
		SDL_GPUTexture * activeDepth = useHdr ? m_depthTarget : m_uiDepthTarget;
		bool & activeColorInit = useHdr ? hdrInitialized : outputInitialized;
		bool & activeDepthInit = useHdr ? sceneDepthInitialized : uiDepthInitialized;
		
		SDL_GPUColorTargetInfo colorInfo = { };
		colorInfo.texture = activeColor;
		colorInfo.clear_color = cc;
		colorInfo.load_op = dontCareC
		                    ? SDL_GPU_LOADOP_DONT_CARE
		                    : (clearC ? SDL_GPU_LOADOP_CLEAR
		                              : (activeColorInit ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR));
		colorInfo.store_op = SDL_GPU_STOREOP_STORE;
		
		SDL_GPUDepthStencilTargetInfo depthInfo = { };
		depthInfo.texture = activeDepth;
		depthInfo.clear_depth = cd;
		depthInfo.load_op = clearD
		                    ? SDL_GPU_LOADOP_CLEAR
		                    : (activeDepthInit ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR);
		// UI depth is never sampled after the pass -> DONT_CARE keeps it 100% inside on-chip TBDR tile memory!
		depthInfo.store_op = useHdr ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
		depthInfo.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depthInfo.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		
		pass = SDL_BeginGPURenderPass(cmdBuf, &colorInfo, 1, &depthInfo);
		passIsHdr = useHdr;
		activeColorInit = true;
		activeDepthInit = true;
		if(pass) {
			SDL_PushGPUFragmentUniformData(cmdBuf, 1, &m_lightUniforms, sizeof(LightUniforms));
			if(m_indexGpuBuf) {
				SDL_GPUBufferBinding ib = { m_indexGpuBuf, 0 };
				SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
			}
		}
	};
	
	SDL_GPUGraphicsPipeline * boundPipeline = nullptr;
	SDL_GPUBuffer * boundPassIb = nullptr;
	const float scaleX = (width > 0) ? (float(m_sceneWidth) / float(width)) : 1.f;
	const float scaleY = (height > 0) ? (float(m_sceneHeight) / float(height)) : 1.f;
	
	for(size_t ci = 0; ci < m_commands.size(); ci++) {
		const FrameCommand & fc = m_commands[ci];
		if(fc.type == FrameCommand::CmdEnd3DScene) {
			if(pass) {
				SDL_EndGPURenderPass(pass);
				pass = nullptr;
				boundPipeline = nullptr;
				boundPassIb = nullptr;
			}
			SDL_GPUTexture * aoTex = m_dummyWhiteTex;
			SDL_GPUTexture * bloomNear = m_dummyWhiteTex;
			SDL_GPUTexture * bloomWide = m_dummyWhiteTex;
			SDL_GPUTexture * volTex = m_dummyWhiteTex;
			float bloomStr = 0.f;
			float volStr = 0.f;
			runPostProcessPreComposite(cmdBuf, aoTex, bloomNear, bloomWide, volTex, bloomStr, volStr);
			
			// Open unified output pass directly on swapchainTex + memoryless UI depth and keep it open for all 2D HUD!
			beginPass(false, false, SDL_FColor{ 0.f, 0.f, 0.f, 1.f }, true, true, 1.f);
			drawTonemapInPass(cmdBuf, pass, width, height, aoTex, bloomNear, bloomWide, volTex, bloomStr, volStr);
			if(pass) {
				SDL_PushGPUFragmentUniformData(cmdBuf, 1, &m_lightUniforms, sizeof(LightUniforms));
				if(m_indexGpuBuf) {
					SDL_GPUBufferBinding ib = { m_indexGpuBuf, 0 };
					SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
					boundPassIb = m_indexGpuBuf;
				}
			}
			boundPipeline = nullptr;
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
			const bool wantHdrClear = c.inHdr && (m_hdrTarget != nullptr);
			// In 2D UI pass: never split the TBDR render pass on a depth-only clear!
			if(!wantHdrClear && pass && !passIsHdr && !c.clearColor && c.clearDepth) {
				bool anyDepthAhead = false;
				for(size_t look = ci + 1; look < m_commands.size(); look++) {
					if(m_commands[look].type == FrameCommand::CmdDraw) {
						const DrawCmd & nd = m_draws[m_commands[look].index];
						if(!(nd.inHdr && m_hdrTarget) && (nd.state.getDepthTest() || nd.state.getDepthWrite())) {
							anyDepthAhead = true;
							break;
						}
					} else if(m_commands[look].type == FrameCommand::CmdEnd3DScene) {
						break;
					}
				}
				if(anyDepthAhead && m_pipeUiDepthClear) {
					SDL_BindGPUGraphicsPipeline(pass, m_pipeUiDepthClear);
					SDL_GPUViewport cvp = { 0.f, 0.f, float(width), float(height), c.depth, c.depth };
					SDL_SetGPUViewport(pass, &cvp);
					SDL_Rect csc = { 0, 0, int(width), int(height) };
					SDL_SetGPUScissor(pass, &csc);
					SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
					boundPipeline = nullptr;
				}
				continue;
			}
			beginPass(wantHdrClear, c.clearColor, c.color, false, c.clearDepth, c.depth);
			boundPipeline = nullptr;
			boundPassIb = m_indexGpuBuf;
		} else {
			const DrawCmd & d = m_draws[fc.index];
			bool wantHdr = d.inHdr && (m_hdrTarget != nullptr);
			if(!pass || passIsHdr != wantHdr) {
				beginPass(wantHdr, false, SDL_FColor{ 0.f, 0.f, 0.f, 1.f }, false, false, 1.f);
				boundPipeline = nullptr;
				boundPassIb = m_indexGpuBuf;
			}
			SDL_GPUGraphicsPipeline * pipe = getOrCreatePipeline(d.layout, d.topology, d.fillMode, d.state, wantHdr);
			if(!pipe) {
				continue;
			}
			if(pipe != boundPipeline) {
				SDL_BindGPUGraphicsPipeline(pass, pipe);
				boundPipeline = pipe;
			}
			
			const float sx = wantHdr ? scaleX : 1.f;
			const float sy = wantHdr ? scaleY : 1.f;
			const int passW = int(wantHdr ? m_sceneWidth : width);
			const int passH = int(wantHdr ? m_sceneHeight : height);
			
			SDL_GPUViewport vp = {
				float(d.viewport.left) * sx,
				float(d.viewport.top) * sy,
				std::max(1.f, float(d.viewport.width()) * sx),
				std::max(1.f, float(d.viewport.height()) * sy),
				0.f,
				1.f
			};
			SDL_SetGPUViewport(pass, &vp);
			
			SDL_Rect sc;
			if(d.scissor.isValid()) {
				sc.x = std::max<int>(0, int(std::floor(float(d.scissor.left) * sx)));
				sc.y = std::max<int>(0, int(std::floor(float(d.scissor.top) * sy)));
				int right = int(std::ceil(float(d.scissor.right) * sx));
				int bottom = int(std::ceil(float(d.scissor.bottom) * sy));
				sc.w = std::max<int>(0, std::min<int>(passW - sc.x, right - sc.x));
				sc.h = std::max<int>(0, std::min<int>(passH - sc.y, bottom - sc.y));
			} else {
				sc = { 0, 0, passW, passH };
			}
			SDL_SetGPUScissor(pass, &sc);
			
			if(d.layout == LayoutMesh) {
				SDL_PushGPUVertexUniformData(cmdBuf, 0, &d.meshVsUniforms, sizeof(MeshVsUniforms));
			} else {
				SDL_PushGPUVertexUniformData(cmdBuf, 0, &d.vsUniforms, sizeof(VsUniforms));
			}
			SDL_PushGPUFragmentUniformData(cmdBuf, 0, &d.fsUniforms, sizeof(FsUniforms));
			
			SDL_GPUTextureSamplerBinding bindings[6];
			SDL_GPUSampler * smp0 = nullptr;
			for(int s = 0; s < 3; s++) {
				SDLGpuTexture * t = d.textures[s];
				SDL_GPUTexture * texHandle = m_dummyWhiteTex;
				if(t && t->getHandle()) {
					texHandle = t->isGpuReady() ? t->getHandle() : (t->hasMipmaps() ? m_dummyMidGrayTex : m_dummyWhiteTex);
				}
				auto sit = m_samplers.find(d.samplerKeys[s]);
				SDL_GPUSampler * smp = (sit != m_samplers.end())
				                       ? sit->second
				                       : getOrCreateSampler(0, TextureStage::WrapRepeat,
				                                            TextureStage::FilterLinear,
				                                            TextureStage::FilterLinear, false, 0.f, 1.f);
				if(s == 0) {
					smp0 = smp;
				}
				bindings[s] = { texHandle, smp };
			}
			auto normIt = m_samplers.find(d.normalSamplerKey);
			SDL_GPUSampler * normSmp = (normIt != m_samplers.end()) ? normIt->second : smp0;
			auto ormIt = m_samplers.find(d.ormSamplerKey);
			SDL_GPUSampler * ormSmp = (ormIt != m_samplers.end()) ? ormIt->second : smp0;
			SDL_GPUTexture * normalHandle = (d.textures[0] && d.textures[0]->hasNormalMap())
			                                ? d.textures[0]->getNormalHandle()
			                                : m_dummyFlatNormalTex;
			SDL_GPUTexture * ormHandle = (d.textures[0] && d.textures[0]->hasOrmMap())
			                             ? d.textures[0]->getOrmHandle()
			                             : m_dummyDefaultOrmTex;
			SDL_GPUTexture * shadowHandle = m_shadowAtlas
			                                ? m_shadowAtlas
			                                : (m_dummyShadowDepthTex ? m_dummyShadowDepthTex : m_dummyWhiteTex);
			SDL_GPUSampler * shadowSmp = m_shadowCompareSampler ? m_shadowCompareSampler : m_postNearestSampler;
			bindings[3] = { normalHandle, normSmp };
			bindings[4] = { ormHandle, ormSmp };
			bindings[5] = { shadowHandle, shadowSmp };
			SDL_BindGPUFragmentSamplers(pass, 0, bindings, 6);
			
			SDL_GPUBuffer * activeVb = d.customVertexBuf ? d.customVertexBuf : m_vertexGpuBuf;
			SDL_GPUBufferBinding vb = { activeVb, d.vertexByteOffset };
			SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
			
			if(d.indexed) {
				SDL_GPUBuffer * activeIb = d.customIndexBuf ? d.customIndexBuf : m_indexGpuBuf;
				if(activeIb && activeIb != boundPassIb) {
					SDL_GPUBufferBinding ib = { activeIb, 0 };
					SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
					boundPassIb = activeIb;
				}
				SDL_DrawGPUIndexedPrimitives(pass, d.indexCount, 1, d.firstIndex, 0, 0);
			} else {
				SDL_DrawGPUPrimitives(pass, d.vertexCount, 1, 0, 0);
			}
		}
	}
	
	if(!pass && !outputInitialized) {
		beginPass(false, true, SDL_FColor{ 0.f, 0.f, 0.f, 1.f }, false, true, 1.f);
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
	m_sceneHadAntialiasing = false;
	if(m_device && !m_deferredBufferReleases.empty()) {
		for(SDL_GPUBuffer * b : m_deferredBufferReleases) {
			if(b) SDL_ReleaseGPUBuffer(m_device, b);
		}
		m_deferredBufferReleases.clear();
	}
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
		flushPendingTextureUploads(cmdBuf);
		SDL_SubmitGPUCommandBuffer(cmdBuf);
		resetFrameState();
		return;
	}
	
	// Render Tonemap + 2D HUD directly into swapchainTex (zero intermediate 22.5 MB m_colorTarget or blit!)
	flushFrameToTarget(cmdBuf, swapchainTex, swapW, swapH);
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
	const u32 w = u32(pw);
	const u32 h = u32(ph);
	
	SDL_GPUTextureCreateInfo snapInfo = { };
	snapInfo.type = SDL_GPU_TEXTURETYPE_2D;
	snapInfo.format = m_colorFormat;
	snapInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	snapInfo.width = w;
	snapInfo.height = h;
	snapInfo.layer_count_or_depth = 1;
	snapInfo.num_levels = 1;
	snapInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
	SDL_GPUTexture * snapTex = SDL_CreateGPUTexture(m_device, &snapInfo);
	if(!snapTex) {
		return false;
	}
	
	SDL_GPUCommandBuffer * cmdBuf = SDL_AcquireGPUCommandBuffer(m_device);
	if(!cmdBuf) {
		SDL_ReleaseGPUTexture(m_device, snapTex);
		return false;
	}
	
	ensureRenderTargets(w, h);
	if(!m_commands.empty()) {
		flushFrameToTarget(cmdBuf, snapTex, w, h);
	} else if(m_hdrTarget && m_uiDepthTarget && m_pipeTonemap) {
		SDL_GPUColorTargetInfo cInfo = { };
		cInfo.texture = snapTex;
		cInfo.load_op = SDL_GPU_LOADOP_DONT_CARE;
		cInfo.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPUDepthStencilTargetInfo dInfo = { };
		dInfo.texture = m_uiDepthTarget;
		dInfo.clear_depth = 1.f;
		dInfo.load_op = SDL_GPU_LOADOP_CLEAR;
		dInfo.store_op = SDL_GPU_STOREOP_DONT_CARE;
		dInfo.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		dInfo.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass * p = SDL_BeginGPURenderPass(cmdBuf, &cInfo, 1, &dInfo);
		if(p) {
			SDL_GPUTexture * aoTex = m_aoTarget ? m_aoTarget : m_dummyWhiteTex;
			SDL_GPUTexture * bNear = m_bloomNearA ? m_bloomNearA : m_dummyWhiteTex;
			SDL_GPUTexture * bWide = m_bloomWideA ? m_bloomWideA : bNear;
			SDL_GPUTexture * vTex = m_volTarget ? m_volTarget : m_dummyWhiteTex;
			drawTonemapInPass(cmdBuf, p, w, h, aoTex, bNear, bWide, vTex,
			                  m_bloomNearA ? 0.22f : 0.f, m_volTarget ? 1.f : 0.f);
			SDL_EndGPURenderPass(p);
		}
	} else {
		SDL_CancelGPUCommandBuffer(cmdBuf);
		SDL_ReleaseGPUTexture(m_device, snapTex);
		return false;
	}
	
	const u32 byteSize = w * h * 4;
	SDL_GPUTransferBufferCreateInfo tbInfo = { };
	tbInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	tbInfo.size = byteSize;
	SDL_GPUTransferBuffer * tb = SDL_CreateGPUTransferBuffer(m_device, &tbInfo);
	if(!tb) {
		SDL_CancelGPUCommandBuffer(cmdBuf);
		SDL_ReleaseGPUTexture(m_device, snapTex);
		return false;
	}
	
	SDL_GPUCopyPass * copyPass = SDL_BeginGPUCopyPass(cmdBuf);
	SDL_GPUTextureRegion src = { };
	src.texture = snapTex;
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
	SDL_ReleaseGPUTexture(m_device, snapTex);
	
	const u8 * mapped = static_cast<const u8 *>(SDL_MapGPUTransferBuffer(m_device, tb, false));
	if(!mapped) {
		SDL_ReleaseGPUTransferBuffer(m_device, tb);
		return false;
	}
	
	const bool isBgra = (m_colorFormat == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM
	                     || m_colorFormat == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB);
	image.create(w, h, Image::Format_R8G8B8);
	u8 * out = image.getData();
	const size_t pixels = size_t(w) * size_t(h);
	if(isBgra) {
		for(size_t i = 0; i < pixels; i++) {
			out[i * 3 + 0] = mapped[i * 4 + 2];
			out[i * 3 + 1] = mapped[i * 4 + 1];
			out[i * 3 + 2] = mapped[i * 4 + 0];
		}
	} else {
		for(size_t i = 0; i < pixels; i++) {
			out[i * 3 + 0] = mapped[i * 4 + 0];
			out[i * 3 + 1] = mapped[i * 4 + 1];
			out[i * 3 + 2] = mapped[i * 4 + 2];
		}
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
