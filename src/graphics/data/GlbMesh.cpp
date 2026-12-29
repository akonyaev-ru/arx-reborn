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

#include "graphics/data/GlbMesh.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>

#include "graphics/data/TextureContainer.h"
#include "io/log/Logger.h"
#include "io/resource/PakReader.h"
#include "platform/ProgramOptions.h"

namespace arx_glb_cache {

bool g_disableGlbOverride = false;
std::unordered_map<std::string, std::shared_ptr<GpuMeshOverride>> g_glbCache;

void disableGlbOverrideOption() {
	g_disableGlbOverride = true;
}

std::string toLowerAscii(std::string_view sv) {
	std::string out(sv);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
		return char(std::tolower(c));
	});
	return out;
}

} // namespace arx_glb_cache

ARX_PROGRAM_OPTION("no-glb", "", "Disable glTF (.glb) 3D mesh overrides and render original .ftl geometry",
                   &arx_glb_cache::disableGlbOverrideOption)

bool isGlbMeshOverrideDisabled() {
	return arx_glb_cache::g_disableGlbOverride;
}

std::shared_ptr<GpuMeshOverride> loadGlbMeshOverride(const res::path & glbResPath,
                                                     const EERIE_3DOBJ & baseObj) {
	using namespace arx_glb_cache;
	if(g_disableGlbOverride || !g_resources) {
		return nullptr;
	}
	
	const std::string key = glbResPath.string();
	auto cached = g_glbCache.find(key);
	if(cached != g_glbCache.end()) {
		return cached->second;
	}
	
	PakFile * pf = g_resources->getFile(glbResPath);
	if(!pf) {
		return nullptr;
	}
	
	std::string bytes = pf->read();
	if(bytes.empty()) {
		return nullptr;
	}
	
	std::vector<GlbMaterialSlotHint> hints(baseObj.materials.size());
	for(MaterialId matId : baseObj.materials.handles()) {
		GlbMaterialSlotHint & h = hints[size_t(matId)];
		if(TextureContainer * tc = baseObj.materials[matId]) {
			std::string stem = toLowerAscii(tc->m_texName.string());
			size_t slash = stem.find_last_of("/\\");
			if(slash != std::string::npos) {
				stem = stem.substr(slash + 1);
			}
			h.textureStem = std::move(stem);
		}
		size_t totalFaces = 0;
		size_t transFaces = 0;
		size_t glowFaces = 0;
		size_t dblFaces = 0;
		float transSum = 0.f;
		for(const EERIE_FACE & face : baseObj.facelist) {
			if(face.material != matId) {
				continue;
			}
			totalFaces++;
			if(face.facetype & POLY_TRANS) {
				transFaces++;
				transSum += face.transval;
			}
			if(face.facetype & POLY_GLOW) {
				glowFaces++;
			}
			if(face.facetype & POLY_DOUBLESIDED) {
				dblFaces++;
			}
		}
		if(totalFaces > 0) {
			if(transFaces * 2 >= totalFaces) {
				h.inheritedFlags |= POLY_TRANS;
				h.inheritedTransval = transSum / float(std::max<size_t>(1, transFaces));
			}
			if(glowFaces * 2 >= totalFaces) {
				h.inheritedFlags |= POLY_GLOW;
			}
			if(dblFaces * 2 >= totalFaces) {
				h.inheritedFlags |= POLY_DOUBLESIDED;
			}
		}
	}
	
	auto parsed = loadGlbMeshFromMemory(bytes.data(), bytes.size(), glbResPath, hints);
	if(parsed) {
		LogInfo << "Loaded glTF mesh override: " << glbResPath
		        << " (" << parsed->vertices.size() << " verts, "
		        << (parsed->indices.size() / 3) << " tris, "
		        << parsed->submeshes.size() << " submeshes)";
	} else {
		LogWarning << "Failed to parse glTF mesh override: " << glbResPath;
	}
	g_glbCache.emplace(key, parsed);
	return parsed;
}

void clearGlbMeshOverrideCache() {
	arx_glb_cache::g_glbCache.clear();
}
