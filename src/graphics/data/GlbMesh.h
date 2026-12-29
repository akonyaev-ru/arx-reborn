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

#ifndef ARX_GRAPHICS_DATA_GLBMESH_H
#define ARX_GRAPHICS_DATA_GLBMESH_H

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "graphics/BaseGraphicsTypes.h"
#include "graphics/GraphicsTypes.h"
#include "io/resource/ResourcePath.h"
#include "math/Vector.h"
#include "platform/Platform.h"

struct EERIE_3DOBJ;

struct GpuMeshVertex {
	Vec3f pos = Vec3f(0.f);
	Vec3f norm = Vec3f(0.f, -1.f, 0.f);
	Vec2f uv = Vec2f(0.f);
};

static_assert(sizeof(GpuMeshVertex) == 32, "GpuMeshVertex must be 32 bytes tightly packed");

struct GpuSubMesh {
	u32 firstIndex = 0;
	u32 indexCount = 0;
	MaterialId materialIndex;
	PolyType extraFlags;
	float transval = 0.f;
	bool doubleSided = false;
};

struct GpuMeshOverride {
	res::path sourcePath;
	std::vector<GpuMeshVertex> vertices;
	std::vector<u32> indices;
	std::vector<GpuSubMesh> submeshes;
	Vec3f localMin = Vec3f(0.f);
	Vec3f localMax = Vec3f(0.f);
	u64 gpuMeshId = 0;
};

struct GlbMaterialSlotHint {
	std::string textureStem;
	PolyType inheritedFlags;
	float inheritedTransval = 0.f;
};

/*!
 * Parse a glTF 2.0 binary (.glb) buffer into an Arx-space GpuMeshOverride.
 * Applies an orthogonal R_x(180 deg) transform (x, -y, -z) (det = +1, preserves CCW winding)
 * matching Arx (-Y up) <-> Blender/glTF (+Y up) conventions.
 */
std::shared_ptr<GpuMeshOverride> loadGlbMeshFromMemory(const void * data, size_t size,
                                                       const res::path & sourcePath,
                                                       const std::vector<GlbMaterialSlotHint> & materialHints);

/*!
 * Load (and cache) an optional .glb remaster mesh override for a rigid EERIE_3DOBJ.
 * Returns nullptr if no matching .glb exists or if the file is invalid.
 */
std::shared_ptr<GpuMeshOverride> loadGlbMeshOverride(const res::path & glbResPath,
                                                     const EERIE_3DOBJ & baseObj);

//! Clear cached glTF overrides (e.g. on renderer shutdown).
void clearGlbMeshOverrideCache();

//! Whether --no-glb CLI override was passed.
bool isGlbMeshOverrideDisabled();

#endif // ARX_GRAPHICS_DATA_GLBMESH_H
