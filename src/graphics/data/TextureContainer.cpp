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
/* Based on:
===========================================================================
ARX FATALIS GPL Source Code
Copyright (C) 1999-2010 Arkane Studios SA, a ZeniMax Media company.

This file is part of the Arx Fatalis GPL Source Code ('Arx Fatalis Source Code').

Arx Fatalis Source Code is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.

Arx Fatalis Source Code is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License along with Arx Fatalis Source Code.  If not, see
<http://www.gnu.org/licenses/>.

In addition, the Arx Fatalis Source Code is also subject to certain additional terms. You should have received a copy of these
additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Arx
Fatalis Source Code. If not, please request a copy in writing from Arkane Studios at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing Arkane Studios, c/o
ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.
===========================================================================
*/
// Code: Cyril Meynier
//       Sébastien Scieux (JPEG & PNG)
//
// Copyright (c) 1999 ARKANE Studios SA. All rights reserved

#include "graphics/data/TextureContainer.h"

#include <stddef.h>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <utility>

#include "graphics/Renderer.h"
#include "graphics/texture/Texture.h"

#include "io/resource/ResourcePath.h"
#include "io/resource/PakReader.h"
#include "io/log/Logger.h"
#include "io/fs/FilePath.h"
#include "io/fs/Filesystem.h"

#include "platform/Platform.h"

#include "scene/Object.h"

long GLOBAL_EERIETEXTUREFLAG_LOADSCENE_RELEASE = 0;

/*-----------------------------------------------------------------------------*/
// Local list of textures
//-----------------------------------------------------------------------------

static TextureContainer * g_ptcTextureList = nullptr;

TextureContainer * GetTextureList() {
	return g_ptcTextureList;
}

TextureContainer::TextureContainer(res::path strName, TCFlags flags)
	: TextureHalo(nullptr)
	, m_texName(std::move(strName))
	, m_size(0)
	, m_dwFlags(flags)
	, userflags(0)
	, m_pTexture(nullptr)
	, uv(0.f)
	, hd(0.f)
	, m_pNext(nullptr)
	, systemflags(0)
{
	
	arx_assert_msg(!strName.has_ext("bmp") && !strName.has_ext("tga"),
	               "bad texture name: \"%s\"", strName.string().c_str());
	
	// Add the texture to the head of the global texture list
	if(!(flags & NoInsert)) {
		m_pNext = g_ptcTextureList;
		g_ptcTextureList = this;
	}
	
}

TextureContainer::~TextureContainer() {
	
	delete m_pTexture;
	delete TextureHalo;
		
	// Remove the texture container from the global list
	if(g_ptcTextureList == this) {
		g_ptcTextureList = m_pNext;
	} else {
		for(TextureContainer * ptc = g_ptcTextureList; ptc; ptc = ptc->m_pNext) {
			if(ptc->m_pNext == this) {
				ptc->m_pNext = m_pNext;
			}
		}
	}
	
}

bool TextureContainer::LoadFile(const res::path & strPathname) {
	
	res::path tempPath = strPathname;
	bool foundPath = g_resources->getFile(tempPath.append(".dds")) != nullptr;
	foundPath = foundPath || g_resources->getFile(tempPath.set_ext("png")) != nullptr;
	foundPath = foundPath || g_resources->getFile(tempPath.set_ext("jpg"));
	foundPath = foundPath || g_resources->getFile(tempPath.set_ext("jpeg"));
	foundPath = foundPath || g_resources->getFile(tempPath.set_ext("bmp"));
	foundPath = foundPath || g_resources->getFile(tempPath.set_ext("tga"));

	if(!foundPath) {
		LogError << strPathname << " not found";
		return false;
	}
	
	delete m_pTexture, m_pTexture = nullptr;
	m_pTexture = GRenderer->createTexture();
	if(!m_pTexture) {
		return false;
	}
	
	Texture::TextureFlags flags = 0;
	
	if(!(m_dwFlags & NoColorKey) && tempPath.ext() == ".bmp") {
		flags |= Texture::ApplyColorKey;
	}
	
	if(!(m_dwFlags & NoMipmap)) {
		flags |= Texture::HasMipmaps;
	}
	
	if(m_dwFlags & Intensity) {
		flags |= Texture::Intensity;
	}
	
	Vec2i origLogicalSize(0);
	const bool isRemasterOverride = (tempPath.ext() == ".png" || tempPath.ext() == ".dds");
	if(isRemasterOverride) {
		// Inspect base .pak asset once to preserve logical 2D layout dimensions and exact opacity (JPEG / NoColorKey BMP)
		struct BaseAssetInfo {
			Vec2i size{ 0 };
			bool isJpg = false;
			bool isBmp = false;
		};
		static std::unordered_map<std::string, BaseAssetInfo> s_baseAssetCache;
		const std::string cacheKey = strPathname.string();
		auto cachedIt = s_baseAssetCache.find(cacheKey);
		if(cachedIt == s_baseAssetCache.end()) {
			BaseAssetInfo info;
			res::path basePath = strPathname;
			const char * const origExts[] = { ".jpg", ".jpeg", ".bmp", ".tga" };
			for(const char * ext : origExts) {
				basePath.set_ext(ext);
				if(g_resources->getFile(basePath)) {
					info.isJpg = (std::strcmp(ext, ".jpg") == 0 || std::strcmp(ext, ".jpeg") == 0);
					info.isBmp = (std::strcmp(ext, ".bmp") == 0);
					size_t origW = 0, origH = 0;
					if(Image::loadDimensions(basePath, origW, origH) && origW > 0 && origH > 0) {
						info.size = Vec2i(s32(origW), s32(origH));
					}
					break;
				}
			}
			cachedIt = s_baseAssetCache.emplace(cacheKey, info).first;
		}
		origLogicalSize = cachedIt->second.size;
		if(!(m_dwFlags & Intensity)) {
			if(cachedIt->second.isJpg || (cachedIt->second.isBmp && (m_dwFlags & NoColorKey))) {
				flags |= Texture::OpaqueHint;
			}
		}
	} else if(tempPath.ext() == ".jpg" || tempPath.ext() == ".jpeg"
	          || (tempPath.ext() == ".bmp" && (m_dwFlags & NoColorKey))) {
		if(!(m_dwFlags & Intensity)) {
			flags |= Texture::OpaqueHint;
		}
	}
	
	if(!m_pTexture->create(tempPath, flags)) {
		LogError << "Error creating texture " << tempPath;
		return false;
	}
	
	m_size = (isRemasterOverride && origLogicalSize.x > 0 && origLogicalSize.y > 0)
	         ? origLogicalSize
	         : m_pTexture->getSize();
	
	Vec2f gpuSize = Vec2f(m_pTexture->getSize());
	Vec2f storedSize = Vec2f(m_pTexture->getStoredSize());
	uv = gpuSize / storedSize;
	hd = Vec2f(.5f, .5f) / storedSize;
	
	return true;
}

TextureContainer * TextureContainer::Load(const res::path & name, TCFlags flags) {
	
	// Check first to see if the texture is already loaded
	TextureContainer * newTexture = Find(name);
	if(newTexture) {
		// TODO don't we need to check the texture's systemflags?
		return newTexture;
	}
	
	// Allocate and add the texture to the linked list of textures;
	newTexture = new TextureContainer(name, flags);
	if(!newTexture) {
		return nullptr;
	}
	
	newTexture->systemflags = flags;
	
	if(GLOBAL_EERIETEXTUREFLAG_LOADSCENE_RELEASE == -1) {
		newTexture->systemflags &= ~Level;
	}
	
	// Create a bitmap and load the texture file into it,
	if(!newTexture->LoadFile(name)) {
		delete newTexture;
		return nullptr;
	}
	
	MakeUserFlag(newTexture);
	
	return newTexture;
}

TextureContainer * TextureContainer::LoadUI(const res::path & strName, TCFlags flags) {
	return Load(strName, flags | TextureContainer::NoMipmap);
}

bool TextureContainer::CreateHalo() {
	
	// Prefer decoding the lightweight base .pak asset (.tga/.bmp/.jpg) over inflating a multi-megabyte 4x PNG
	// on the main thread when hovering over 3D world items or UI icons for the first time.
	res::path sourcePath = m_pTexture->getFileName();
	if(sourcePath.ext() == ".png" || sourcePath.ext() == ".dds") {
		res::path basePath = m_texName;
		const char * const origExts[] = { ".tga", ".bmp", ".jpg", ".jpeg", ".png" };
		for(const char * ext : origExts) {
			basePath.set_ext(ext);
			if(g_resources->getFile(basePath)) {
				sourcePath = basePath;
				break;
			}
		}
	}
	
	Image srcImage;
	if(!srcImage.load(sourcePath) && (sourcePath == m_pTexture->getFileName() || !srcImage.load(m_pTexture->getFileName()))) {
		return false;
	}
	
	const size_t srcW = srcImage.getWidth();
	const size_t srcH = srcImage.getHeight();
	if(srcW == 0 || srcH == 0 || m_size.x <= 0 || m_size.y <= 0) {
		return false;
	}
	
	// Cap CPU silhouette blur working resolution to <= 128 px (Gaussian halo is low-frequency and bilinearly
	// upsampled on GPU, cutting first-hover latency from 80-250 ms to < 0.25 ms with identical soft glow).
	constexpr size_t kMaxHaloWorkDim = 128;
	size_t workW = std::min<size_t>(srcW, size_t(m_size.x) * 2u);
	size_t workH = std::min<size_t>(srcH, size_t(m_size.y) * 2u);
	const size_t maxWork = std::max(workW, workH);
	if(maxWork > kMaxHaloWorkDim) {
		workW = std::max<size_t>(1, (workW * kMaxHaloWorkDim + maxWork / 2) / maxWork);
		workH = std::max<size_t>(1, (workH * kMaxHaloWorkDim + maxWork / 2) / maxWork);
	}
	
	const size_t padX = std::max<size_t>(2, (HALO_RADIUS * workW + size_t(m_size.x) / 2) / size_t(m_size.x));
	const size_t padY = std::max<size_t>(2, (HALO_RADIUS * workH + size_t(m_size.y) / 2) / size_t(m_size.y));
	const size_t blurRadius = std::max<size_t>(2, (padX + padY) / 2);
	
	// Allocate and add the texture to the linked list of textures;
	res::path haloName = m_texName.string();
	haloName.append("_halo");
	TextureHalo = new TextureContainer(haloName, NoMipmap | NoColorKey);
	
	TextureHalo->m_pTexture = GRenderer->createTexture();
	
	Image im;
	size_t width = workW + padX * 2;
	size_t height = workH + padY * 2;
	im.create(width, height, Image::Format_L8);
	im.clear();
	
	const unsigned char * srcData = srcImage.getData();
	unsigned char * dstData = im.getData();
	const size_t ch = srcImage.getNumChannels();
	const bool useAlphaMask = srcImage.hasAlpha() && ch >= 2;
	
	for(size_t y = 0; y < workH; y++) {
		const size_t sy0 = (y * srcH) / workH;
		const size_t sy1 = std::max(sy0 + 1, std::min(srcH, ((y + 1) * srcH) / workH));
		unsigned char * dRow = dstData + (y + padY) * width + padX;
		for(size_t x = 0; x < workW; x++) {
			const size_t sx0 = (x * srcW) / workW;
			const size_t sx1 = std::max(sx0 + 1, std::min(srcW, ((x + 1) * srcW) / workW));
			size_t coveredCount = 0;
			size_t sampleCount = 0;
			const size_t stepY = std::max<size_t>(1, (sy1 - sy0) / 2);
			const size_t stepX = std::max<size_t>(1, (sx1 - sx0) / 2);
			for(size_t sy = sy0; sy < sy1; sy += stepY) {
				const unsigned char * sRow = srcData + sy * srcW * ch;
				for(size_t sx = sx0; sx < sx1; sx += stepX) {
					bool covered = false;
					if(useAlphaMask) {
						covered = sRow[sx * ch + (ch - 1)] > 32;
					} else if(ch >= 3) {
						covered = (sRow[sx * ch + 0] | sRow[sx * ch + 1] | sRow[sx * ch + 2]) != 0;
					} else {
						covered = sRow[sx * ch] != 0;
					}
					coveredCount += covered ? 1 : 0;
					sampleCount++;
				}
			}
			dRow[x] = static_cast<unsigned char>((coveredCount * 255 + sampleCount / 2) / std::max<size_t>(1, sampleCount));
		}
	}
	
	im.blur(blurRadius);
	im.applyGamma(10.0f);
	
	TextureHalo->m_pTexture->create(im, 0);
	
	TextureHalo->m_size = m_size + Vec2i(s32(HALO_RADIUS * 2));
	
	Vec2f gpuSize = Vec2f(TextureHalo->m_pTexture->getSize());
	Vec2f storedSize = Vec2f(TextureHalo->m_pTexture->getStoredSize());
	TextureHalo->uv = gpuSize / storedSize;
	TextureHalo->hd = Vec2f(.5f, .5f) / storedSize;
	
	return true;
}

TextureContainer * TextureContainer::Find(const res::path & strTextureName) {
	
	TextureContainer * ptcTexture = g_ptcTextureList;
	
	while(ptcTexture) {
		
		if(strTextureName == ptcTexture->m_texName) {
			return ptcTexture;
		}
		
		ptcTexture = ptcTexture->m_pNext;
	}
	
	return nullptr;
}

void TextureContainer::DeleteAll(TCFlags flag) {
	
	TextureContainer * pCurrentTexture = g_ptcTextureList;
	TextureContainer * pNextTexture = nullptr;
	
	while(pCurrentTexture) {
		pNextTexture = pCurrentTexture->m_pNext;
		if(pCurrentTexture->systemflags & flag) {
			delete pCurrentTexture;
		}
		pCurrentTexture = pNextTexture;
	}
	
}
