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

#ifndef ARX_GRAPHICS_SDLGPU_SDLGPURENDERER_H
#define ARX_GRAPHICS_SDLGPU_SDLGPURENDERER_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>
#include <boost/intrusive/list.hpp>

#include "graphics/Renderer.h"
#include "graphics/Vertex.h"
#include "graphics/VertexBuffer.h"
#include "graphics/texture/Texture.h"
#include "graphics/texture/TextureStage.h"
#include "io/fs/FilePath.h"
#include "math/Rectangle.h"
#include "platform/Platform.h"

class SDLGpuRenderer;

struct GpuPreparedMip {
	u32 width = 0;
	u32 height = 0;
	u32 byteOffset = 0;
	u32 byteSize = 0;
};

struct GpuPreparedPlane {
	std::vector<u8> bytes;
	std::vector<GpuPreparedMip> mips;
	u32 targetW = 0;
	u32 targetH = 0;
	bool prebakedMips = false;
	bool valid = false;
};

struct GpuAsyncTexJob {
	fs::path albedoPath;
	fs::path normalPath;
	fs::path ormPath;
	u32 albedoW = 0;
	u32 albedoH = 0;
	u32 albedoMips = 1;
	bool albedoIsDds = false;
	bool albedoIntensity = false;
	u32 normalW = 0;
	u32 normalH = 0;
	u32 normalMips = 1;
	bool normalIsDds = false;
	bool hasNormal = false;
	u32 ormW = 0;
	u32 ormH = 0;
	u32 ormMips = 1;
	bool ormIsDds = false;
	bool hasOrm = false;
	GpuPreparedPlane albedo;
	GpuPreparedPlane normal;
	GpuPreparedPlane orm;
	std::atomic<bool> finished{ false };
};

class SDLGpuTexture final : public Texture, public boost::intrusive::list_base_hook<> {
	
public:
	
	enum SurfaceKind : u8 {
		SurfaceStandard = 0,
		SurfaceWater = 1,
		SurfaceLava = 2,
		SurfaceMetal = 3,
		SurfaceWetOrIce = 4,
	};
	
	explicit SDLGpuTexture(SDLGpuRenderer * renderer);
	~SDLGpuTexture() override;
	
	bool create() override;
	void upload() override;
	void destroy() override;
	
	SDL_GPUTexture * getHandle() const { return m_handle; }
	SDL_GPUTexture * getNormalHandle() const { return m_normalHandle; }
	SDL_GPUTexture * getOrmHandle() const { return m_ormHandle; }
	bool hasNormalMap() const { return m_normalHandle != nullptr && m_gpuReady; }
	bool hasOrmMap() const { return m_ormHandle != nullptr && m_gpuReady; }
	bool isHardwareSrgb() const { return m_isHardwareSrgb; }
	bool isBc5Normal() const { return m_isBc5Normal; }
	bool isGpuReady() const { return m_gpuReady; }
	void markGpuReady() { m_gpuReady = true; }
	bool hasPrebakedMips() const { return m_prebakedMips; }
	bool hasNormalPrebakedMips() const { return m_normalPrebakedMips; }
	bool hasOrmPrebakedMips() const { return m_ormPrebakedMips; }
	SurfaceKind getSurfaceKind() const { return m_surfaceKind; }
	u32 getMipLevels() const { return m_mipLevels; }
	u32 getNormalMipLevels() const { return m_normalMipLevels; }
	u32 getOrmMipLevels() const { return m_ormMipLevels; }
	Vec2i getNormalSize() const { return m_normalSize; }
	Vec2i getOrmSize() const { return m_ormSize; }
	bool isPendingUpload() const { return m_pendingUpload; }
	void clearPendingUpload() { m_pendingUpload = false; }
	const std::shared_ptr<GpuAsyncTexJob> & getAsyncJob() const { return m_asyncJob; }
	bool adoptFinishedAsyncJob();
	const std::vector<u8> & getStagingRgba() const { return m_stagingRgba; }
	const std::vector<u8> & getNormalStagingRgba() const { return m_normalStagingRgba; }
	const std::vector<u8> & getOrmStagingRgba() const { return m_ormStagingRgba; }
	const std::vector<GpuPreparedMip> & getStagingMips() const { return m_stagingMips; }
	const std::vector<GpuPreparedMip> & getNormalStagingMips() const { return m_normalStagingMips; }
	const std::vector<GpuPreparedMip> & getOrmStagingMips() const { return m_ormStagingMips; }
	void releaseStagingRgba() {
		m_asyncJob.reset();
		m_stagingRgba.clear();
		m_stagingRgba.shrink_to_fit();
		m_normalStagingRgba.clear();
		m_normalStagingRgba.shrink_to_fit();
		m_ormStagingRgba.clear();
		m_ormStagingRgba.shrink_to_fit();
		m_stagingMips.clear();
		m_normalStagingMips.clear();
		m_ormStagingMips.clear();
	}
	
protected:
	
	bool tryRestoreFromResource() override;
	
private:
	
	void loadPbrSidecarMaps();
	void classifySurfaceKind();
	
	SDLGpuRenderer * m_renderer;
	SDL_GPUTexture * m_handle;
	SDL_GPUTexture * m_normalHandle;
	SDL_GPUTexture * m_ormHandle;
	SurfaceKind m_surfaceKind;
	u32 m_mipLevels;
	u32 m_normalMipLevels;
	u32 m_ormMipLevels;
	Vec2i m_normalSize;
	Vec2i m_ormSize;
	bool m_isHardwareSrgb;
	bool m_isBc5Normal;
	bool m_prebakedMips;
	bool m_normalPrebakedMips;
	bool m_ormPrebakedMips;
	bool m_gpuReady;
	bool m_pendingUpload;
	std::shared_ptr<GpuAsyncTexJob> m_asyncJob;
	std::vector<u8> m_stagingRgba;
	std::vector<u8> m_normalStagingRgba;
	std::vector<u8> m_ormStagingRgba;
	std::vector<GpuPreparedMip> m_stagingMips;
	std::vector<GpuPreparedMip> m_normalStagingMips;
	std::vector<GpuPreparedMip> m_ormStagingMips;
	
};

class SDLGpuTextureStage final : public TextureStage {
	
public:
	
	SDLGpuTextureStage(unsigned int stage);
	~SDLGpuTextureStage() override = default;
	
	Texture * getTexture() const override { return m_tex; }
	void setTexture(Texture * pTexture) override;
	void resetTexture() override;
	
	void setColorOp(TextureOp textureOp) override { m_colorOp = textureOp; }
	void setAlphaOp(TextureOp textureOp) override { m_alphaOp = textureOp; }
	
	TextureOp getColorOp() const { return m_colorOp; }
	TextureOp getAlphaOp() const { return m_alphaOp; }
	
	void setMipMapLODBias(float bias) override { m_lodBias = bias; }
	float getMipMapLODBias() const { return m_lodBias; }
	
private:
	
	SDLGpuTexture * m_tex;
	TextureOp m_colorOp;
	TextureOp m_alphaOp;
	float m_lodBias;
	
};

class SDLGpuRenderer final : public Renderer {
	
public:
	
	enum VertexLayout : u8 {
		LayoutTL = 0,
		LayoutSMY = 1,
		LayoutSMY3 = 2,
		LayoutMesh = 3,
	};
	
	explicit SDLGpuRenderer(SDL_Window * window = nullptr);
	~SDLGpuRenderer() override;
	
	bool createDevice(SDL_Window * window, bool debugMode);
	bool isDeviceValid() const { return m_device != nullptr; }
	const char * getBackendDriverName() const;
	
	void initialize() override;
	void beforeResize(bool wasOrIsFullscreen) override;
	void afterResize() override;
	
	void SetViewMatrix(const glm::mat4x4 & matView) override;
	void SetProjectionMatrix(const glm::mat4x4 & matProj) override;
	
	void ReleaseAllTextures() override;
	void RestoreAllTextures() override;
	void reloadColorKeyTextures() override;
	
	Texture * createTexture() override;
	
	void SetViewport(const Rect & viewport) override;
	void SetScissor(const Rect & rect) override;
	
	void Clear(BufferFlags bufferFlags, Color clearColor = Color(), float clearDepth = 1.f,
	           size_t nrects = 0, Rect * rect = 0) override;
	
	void SetFogColor(Color color) override;
	void SetFogParams(float fogStart, float fogEnd) override;
	
	void SetAntialiasing(bool enable) override;
	void SetFillMode(FillMode mode) override;
	
	float getMaxSupportedAnisotropy() const override { return m_maxSupportedAnisotropy; }
	void setMaxAnisotropy(float value) override;
	
	AlphaCutoutAntialising getMaxSupportedAlphaCutoutAntialiasing() const override {
		return NoAlphaCutoutAA;
	}
	
	std::unique_ptr<VertexBuffer<TexturedVertex>> createVertexBufferTL(size_t capacity, BufferUsage usage) override;
	std::unique_ptr<VertexBuffer<SMY_VERTEX>> createVertexBuffer(size_t capacity, BufferUsage usage) override;
	std::unique_ptr<VertexBuffer<SMY_VERTEX3>> createVertexBuffer3(size_t capacity, BufferUsage usage) override;
	
	void drawIndexed(Primitive primitive, const TexturedVertex * vertices, size_t nvertices,
	                 unsigned short * indices, size_t nindices) override;
	
	bool getSnapshot(Image & image) override;
	bool getSnapshot(Image & image, size_t width, size_t height) override;
	
	void begin3DScene() override;
	void end3DScene() override;
	[[nodiscard]] bool usesGpuDynamicLighting() const override { return m_postProcessEnabled && m_in3DScene; }
	[[nodiscard]] size_t getMaxTextureSize() const override { return 16384; }
	void setRemasterGraphics(bool enabled) override;
	[[nodiscard]] bool isRemasterGraphicsEnabled() const override { return m_requestedPostProcess; }
	void setRemasterQuality(int quality, int renderScalePercent) override;
	[[nodiscard]] bool isHardwareVSyncBlocking() const override { return m_presentMode == SDL_GPU_PRESENTMODE_VSYNC; }
	[[nodiscard]] bool supportsStaticMeshDraw() const override { return m_device != nullptr && m_vsMesh != nullptr; }
	void drawStaticMesh(const GpuMeshOverride & mesh, u32 firstIndex, u32 indexCount,
	                    const glm::mat4 & modelMatrix, const glm::vec4 & colorFactor,
	                    const glm::vec4 & colorTermFlags) override;
	[[nodiscard]] bool supportsSrgbAlbedo() const { return m_srgbAlbedoSupported; }
	[[nodiscard]] bool supportsBcn() const { return m_bcnSupported; }
	
	void present();
	bool setVSync(int vsync);
	void setGamma(float gamma) { m_gamma = gamma; }
	
	// Internal helpers called by SDLGpuVertexBuffer & SDLGpuTexture
	void recordDraw(VertexLayout layout, Primitive primitive, const void * vertices,
	                size_t vertexStride, size_t nvertices,
	                const unsigned short * indices, size_t nindices);
	void recordDrawPersistent(VertexLayout layout, Primitive primitive, SDL_GPUBuffer * customVb,
	                          u32 vertexByteOffset, size_t nvertices,
	                          const unsigned short * indices, size_t nindices,
	                          bool hasBounds, const glm::vec3 & aabbMin, const glm::vec3 & aabbMax);
	SDL_GPUBuffer * createOrUpdateStaticVertexBuffer(SDL_GPUBuffer * existing, u32 & existingCap,
	                                                 const void * data, u32 byteSize);
	void releasePersistentBuffer(SDL_GPUBuffer * buf);
	void queueTextureUpload(SDLGpuTexture * texture);
	void enqueueAsyncTextureJob(std::shared_ptr<GpuAsyncTexJob> job);
	void onTextureDestroyed(SDLGpuTexture * texture);
	SDL_GPUDevice * getDevice() const { return m_device; }
	
private:
	
	struct alignas(16) VsUniforms {
		glm::mat4 viewProj;
		glm::mat4 view;
		glm::mat4 invViewProj;
		glm::vec4 viewportScale;
	};
	
	struct alignas(16) MeshVsUniforms {
		glm::mat4 viewProj;
		glm::mat4 view;
		glm::mat4 model;
		glm::vec4 colorFactor;
		glm::vec4 colorTermFlags;
	};
	
	struct alignas(16) ShadowMeshVsUniforms {
		glm::mat4 lightViewProj;
		glm::mat4 model;
	};
	
	struct PersistentGpuMesh {
		SDL_GPUBuffer * vb = nullptr;
		SDL_GPUBuffer * ib = nullptr;
		u32 vertexCount = 0;
		u32 indexCount = 0;
	};
	
	struct PendingBufferUpload {
		SDL_GPUBuffer * dstBuf = nullptr;
		std::vector<u8> bytes;
	};
	
	struct alignas(16) FsUniforms {
		glm::vec4 fogColor;
		glm::vec4 fogParams;
		glm::uvec4 stageColorOps;
		glm::uvec4 stageAlphaOps;
	};
	
	struct alignas(16) GpuLight {
		glm::vec4 posRadius;
		glm::vec4 colorInt;
		glm::vec4 colorSrgb;
		glm::vec4 meta;
	};
	
	struct alignas(16) LightUniforms {
		glm::vec4 cameraPosAndCount;
		glm::vec4 pbrParams;
		glm::vec4 envTime;
		glm::vec4 envSkyColor;
		glm::vec4 envHorizonColor;
		glm::vec4 envGroundColor;
		glm::vec4 shadowPosNear[4];
		glm::vec4 shadowFarEn[4];
		GpuLight lights[32];
	};
	
	struct alignas(16) ShadowVsUniforms {
		glm::mat4 lightViewProj;
		glm::mat4 invCameraViewProj;
		glm::vec4 viewportScale;
	};
	
	struct alignas(16) VolumetricUniforms {
		glm::mat4 invViewProj;
		glm::vec4 cameraPosAndCount;
		glm::vec4 volParams;
		glm::vec4 shadowPosNear[4];
		glm::vec4 shadowFarEn[4];
		glm::vec4 screenAndAmbient;
		glm::vec4 levelFogColor;
		GpuLight lights[32];
	};
	
	struct alignas(16) GtaoUniforms {
		glm::mat4 invProj;
		glm::mat4 proj;
		glm::vec4 texelAndParams;
		glm::vec4 projParams;
		glm::vec4 contactLightView;
		glm::vec4 contactParams;
	};
	
	struct alignas(16) PostVec4Uniform {
		glm::vec4 data;
	};
	
	struct alignas(16) TonemapUniforms {
		glm::vec4 params;
		glm::vec4 screenSize;
		glm::vec4 aaParams;
	};
	
	struct ClearCmd {
		bool clearColor;
		bool clearDepth;
		bool inHdr;
		SDL_FColor color;
		float depth;
	};
	
	struct DrawCmd {
		VertexLayout layout;
		SDL_GPUPrimitiveType topology;
		FillMode fillMode;
		RenderState state;
		bool inHdr;
		Rect viewport;
		Rect scissor;
		u32 vertexByteOffset;
		u32 firstIndex;
		u32 indexCount;
		u32 vertexCount;
		bool indexed;
		VsUniforms vsUniforms;
		MeshVsUniforms meshVsUniforms;
		FsUniforms fsUniforms;
		SDL_GPUBuffer * customVertexBuf;
		SDL_GPUBuffer * customIndexBuf;
		SDLGpuTexture * textures[3];
		u32 samplerKeys[3];
		u32 normalSamplerKey;
		u32 ormSamplerKey;
		bool hasWorldBounds;
		glm::vec3 aabbMin;
		glm::vec3 aabbMax;
	};
	
	struct FrameCommand {
		enum Type : u8 {
			CmdClear,
			CmdDraw,
			CmdEnd3DScene,
		};
		Type type;
		u32 index; // index into m_clears or m_draws
	};
	
	struct ShadowSlotCache {
		glm::vec3 lightPos{ 0.f };
		float zFar = 0.f;
		u64 dynCasterHash = 0;
		bool valid = false;
	};
	
	void shutdown();
	void startAsyncLoaderThreads();
	void stopAsyncLoaderThreads();
	void asyncLoaderLoop();
	void waitForAllAsyncTextureJobs();
	void createShaders();
	void createPostProcessPipelines();
	void prewarmPipelines();
	void createDummyTexture();
	void ensureRenderTargets(u32 width, u32 height);
	void releaseRenderTargets();
	void ensureGpuBuffers(u32 vertexBytes, u32 indexBytes);
	void gatherSceneLights();
	void renderShadowAtlas(SDL_GPUCommandBuffer * cmdBuf);
	void runPostProcessPreComposite(SDL_GPUCommandBuffer * cmdBuf,
	                                SDL_GPUTexture * & outAoTex,
	                                SDL_GPUTexture * & outBloomNear,
	                                SDL_GPUTexture * & outBloomWide,
	                                SDL_GPUTexture * & outVolTex,
	                                float & outBloomStr, float & outVolStr);
	void drawTonemapInPass(SDL_GPUCommandBuffer * cmdBuf, SDL_GPURenderPass * pass, u32 width, u32 height,
	                       SDL_GPUTexture * aoTex, SDL_GPUTexture * bloomNear,
	                       SDL_GPUTexture * bloomWide, SDL_GPUTexture * volTex,
	                       float bloomStr, float volStr);
	void flushFrameToTarget(SDL_GPUCommandBuffer * cmdBuf, SDL_GPUTexture * outputColorTex, u32 width, u32 height);
	void flushPendingTextureUploads(SDL_GPUCommandBuffer * cmdBuf);
	void flushPendingBufferUploads(SDL_GPUCommandBuffer * cmdBuf);
	void resetFrameState();
	
	SDL_GPUGraphicsPipeline * getOrCreatePipeline(VertexLayout layout, SDL_GPUPrimitiveType topology,
	                                              FillMode fillMode, RenderState state, bool inHdr);
	SDL_GPUSampler * getOrCreateSampler(u32 key, TextureStage::WrapMode wrap,
	                                    TextureStage::FilterMode minF, TextureStage::FilterMode magF,
	                                    bool hasMipmaps, float lodBias, float maxAnisoCap);
	u32 makeSamplerKey(TextureStage::WrapMode wrap, TextureStage::FilterMode minF,
	                   TextureStage::FilterMode magF, bool hasMipmaps, float lodBias, float maxAnisoCap) const;
	float clampStageLodBias(float rawBias, float effAniso) const;
	
	SDL_Window * m_window;
	SDL_GPUDevice * m_device;
	bool m_windowClaimed;
	SDL_GPUPresentMode m_presentMode;
	SDL_GPUTextureFormat m_colorFormat;
	SDL_GPUTextureFormat m_hdrFormat;
	SDL_GPUTextureFormat m_depthFormat;
	SDL_GPUTextureFormat m_shadowDepthFormat;
	SDL_GPUTextureFormat m_uiDepthFormat;
	bool m_depthSampleable;
	bool m_srgbAlbedoSupported;
	bool m_bcnSupported;
	bool m_hdrSupported;
	bool m_requestedPostProcess;
	bool m_postProcessEnabled;
	int m_remasterQuality;
	int m_renderScalePercent;
	
	SDL_GPUShader * m_vsTL;
	SDL_GPUShader * m_vsSMY;
	SDL_GPUShader * m_vsSMY3;
	SDL_GPUShader * m_vsMesh;
	SDL_GPUShader * m_fsLegacy;
	SDL_GPUShader * m_fsLegacyOpaque;
	SDL_GPUShader * m_vsFullscreen;
	SDL_GPUShader * m_fsGtao;
	SDL_GPUShader * m_fsAoBlur;
	SDL_GPUShader * m_fsBloomPrefilter;
	SDL_GPUShader * m_fsBloomBlur;
	SDL_GPUShader * m_fsTonemap;
	SDL_GPUShader * m_vsShadowSMY;
	SDL_GPUShader * m_vsShadowTL;
	SDL_GPUShader * m_vsShadowMesh;
	SDL_GPUShader * m_fsShadowDepth;
	SDL_GPUShader * m_fsShadowOpaque;
	SDL_GPUShader * m_fsVolumetric;
	SDL_GPUShader * m_fsVolBlur;
	
	SDL_GPUGraphicsPipeline * m_pipeGtao;
	SDL_GPUGraphicsPipeline * m_pipeAoBlur;
	SDL_GPUGraphicsPipeline * m_pipeBloomPrefilter;
	SDL_GPUGraphicsPipeline * m_pipeBloomBlur;
	SDL_GPUGraphicsPipeline * m_pipeTonemap;
	SDL_GPUGraphicsPipeline * m_pipeUiDepthClear;
	SDL_GPUGraphicsPipeline * m_pipeShadowClear;
	SDL_GPUGraphicsPipeline * m_pipeShadowCutoutSMY;
	SDL_GPUGraphicsPipeline * m_pipeShadowCutoutSMY3;
	SDL_GPUGraphicsPipeline * m_pipeShadowCutoutTL;
	SDL_GPUGraphicsPipeline * m_pipeShadowCutoutMesh;
	SDL_GPUGraphicsPipeline * m_pipeShadowOpaqueSMY[2];
	SDL_GPUGraphicsPipeline * m_pipeShadowOpaqueSMY3[2];
	SDL_GPUGraphicsPipeline * m_pipeShadowOpaqueTL[2];
	SDL_GPUGraphicsPipeline * m_pipeShadowOpaqueMesh[2];
	SDL_GPUGraphicsPipeline * m_pipeVolumetric;
	SDL_GPUGraphicsPipeline * m_pipeVolBlur;
	
	SDL_GPUSampler * m_postLinearSampler;
	SDL_GPUSampler * m_postNearestSampler;
	SDL_GPUSampler * m_shadowCompareSampler;
	
	SDL_GPUTexture * m_hdrTarget;
	SDL_GPUTexture * m_depthTarget;
	SDL_GPUTexture * m_uiDepthTarget;
	SDL_GPUTexture * m_shadowAtlas;
	SDL_GPUTexture * m_aoTarget;
	SDL_GPUTexture * m_aoBlurTemp;
	SDL_GPUTexture * m_volTarget;
	SDL_GPUTexture * m_volBlurTemp;
	SDL_GPUTexture * m_bloomNearA;
	SDL_GPUTexture * m_bloomNearB;
	SDL_GPUTexture * m_bloomWideA;
	SDL_GPUTexture * m_bloomWideB;
	u32 m_targetWidth;
	u32 m_targetHeight;
	u32 m_sceneWidth;
	u32 m_sceneHeight;
	u32 m_halfWidth;
	u32 m_halfHeight;
	u32 m_quarterWidth;
	u32 m_quarterHeight;
	
	SDL_GPUTexture * m_dummyWhiteTex;
	SDL_GPUTexture * m_dummyMidGrayTex;
	SDL_GPUTexture * m_dummyFlatNormalTex;
	SDL_GPUTexture * m_dummyDefaultOrmTex;
	SDL_GPUTexture * m_dummyShadowDepthTex;
	
	LightUniforms m_lightUniforms;
	glm::vec3 m_smoothedEnvSky;
	glm::vec3 m_smoothedEnvHorizon;
	glm::vec3 m_smoothedEnvGround;
	Vec3f m_prevEnvCamPos;
	u64 m_prevEnvTicksMs;
	bool m_envProbeInitialized;
	Vec3f m_prevShadowPositions[4];
	int m_prevShadowCount;
	ShadowSlotCache m_shadowSlotCache[4];
	bool m_shadowAtlasValid;
	u32 m_frameCounter;
	
	std::vector<std::thread> m_loaderThreads;
	std::mutex m_asyncMutex;
	std::condition_variable m_asyncCv;
	std::condition_variable m_asyncDoneCv;
	std::deque<std::shared_ptr<GpuAsyncTexJob>> m_asyncQueue;
	size_t m_asyncInFlight;
	bool m_asyncStop;
	
	SDL_GPUBuffer * m_vertexGpuBuf;
	SDL_GPUTransferBuffer * m_vertexTransferBuf;
	u32 m_vertexBufCapacity;
	
	SDL_GPUBuffer * m_indexGpuBuf;
	SDL_GPUTransferBuffer * m_indexTransferBuf;
	u32 m_indexBufCapacity;
	
	SDL_GPUTransferBuffer * m_texUploadTransferBuf;
	u32 m_texUploadTransferCapacity;
	
	std::unordered_map<u64, SDL_GPUGraphicsPipeline *> m_pipelines;
	std::unordered_map<u32, SDL_GPUSampler *> m_samplers;
	std::unordered_map<u64, PersistentGpuMesh> m_persistentMeshes;
	std::vector<PendingBufferUpload> m_pendingBufferUploads;
	std::vector<SDL_GPUBuffer *> m_deferredBufferReleases;
	
	boost::intrusive::list<SDLGpuTexture> m_textures;
	std::vector<SDLGpuTexture *> m_pendingTextureUploads;
	
	// Per-frame recorded packet
	std::vector<u8> m_frameVertexData;
	std::vector<u32> m_frameIndexData;
	std::vector<ClearCmd> m_clears;
	std::vector<DrawCmd> m_draws;
	std::vector<FrameCommand> m_commands;
	
	// Current logical state
	glm::mat4x4 m_view;
	glm::mat4x4 m_projection;
	glm::mat4x4 m_sceneView;
	glm::mat4x4 m_sceneProjection;
	Rect m_viewport;
	Rect m_scissor;
	Color m_fogColor;
	float m_fogStart;
	float m_fogEnd;
	FillMode m_fillMode;
	float m_maxAnisotropy;
	float m_maxSupportedAnisotropy;
	float m_gamma;
	Vec3f m_sceneCameraPos;
	bool m_in3DScene;
	bool m_sceneHadFog;
	bool m_sceneHadAntialiasing;
	bool m_hasRenderedOffscreen;
	
};

#endif // ARX_GRAPHICS_SDLGPU_SDLGPURENDERER_H
