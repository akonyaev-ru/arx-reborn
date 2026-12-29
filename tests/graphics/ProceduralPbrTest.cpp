/*
 * Copyright 2026 Arx Reborn Team
 *
 * This file is part of Arx Reborn (based on Arx Libertatis).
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

#include "graphics/ProceduralPbrTest.h"

#include <vector>

#include "graphics/sdlgpu/ProceduralPbr.h"

CppUnit::AutoRegisterSuite<ProceduralPbrTest> g_registerProceduralPbrTest;

void ProceduralPbrTest::whitelistClassifierRejectsUiFacesClothTest() {
	using arx::sdlgpu::ProceduralPbrMaterial;
	using arx::sdlgpu::classifyProceduralPbrMaterial;
	
	// Whitelisted architectural & equipment surfaces
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/l2_human_stone_wall01.jpg") == ProceduralPbrMaterial::StoneBrick);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/wood_barrel_01.bmp") == ProceduralPbrMaterial::Wood);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/npc_human_chainmail_armor.jpg") == ProceduralPbrMaterial::Metal);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/[weapon]_sword_steel.bmp") == ProceduralPbrMaterial::Metal);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/wet_stone_floor.jpg") == ProceduralPbrMaterial::WetIce);
	
	// Strictly blacklisted UI, faces, cloth, particles, water, lava
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/interface/book/book_page.bmp") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/npc_human_face_01.jpg") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/npc_merchant_tunic.jpg") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/l1_cavewater01.jpg") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/particles/fire_spark.bmp") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/item_sword[icon].bmp") == ProceduralPbrMaterial::None);
	
	// Audit regressions from real Arx Fatalis data.pak manifest
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/(fx)_cauldronsoup.bmp") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/l7_cave_(flesh)_helm01.jpg") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/item_plate_clean.bmp") == ProceduralPbrMaterial::None);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/[stone]_dwarf_grid.jpg") == ProceduralPbrMaterial::StoneBrick);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/l1_prison_[stone]_chain01.jpg") == ProceduralPbrMaterial::StoneBrick);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/l2_stone_block01.jpg") == ProceduralPbrMaterial::StoneBrick);
	CPPUNIT_ASSERT(classifyProceduralPbrMaterial("graph/obj3d/textures/item_lockpick1.bmp") == ProceduralPbrMaterial::Metal);
}

void ProceduralPbrTest::proceduralNormalAndOrmGenerationTest() {
	using arx::sdlgpu::ProceduralPbrMaterial;
	using arx::sdlgpu::generateProceduralNormalAndOrm;
	
	// Synthetic 16x16 brick wall with a dark horizontal mortar seam across row y=8
	const u32 W = 16, H = 16;
	std::vector<u8> rgba(size_t(W) * H * 4u, 255u);
	for(u32 y = 0; y < H; ++y) {
		const u8 v = (y == 8) ? 30u : 190u;
		for(u32 x = 0; x < W; ++x) {
			const size_t i = (size_t(y) * W + x) * 4u;
			rgba[i + 0] = v;
			rgba[i + 1] = v;
			rgba[i + 2] = v;
			rgba[i + 3] = 255u;
		}
	}
	
	std::vector<u8> nrm, orm;
	CPPUNIT_ASSERT(generateProceduralNormalAndOrm(rgba.data(), W, H, ProceduralPbrMaterial::StoneBrick, nrm, orm));
	CPPUNIT_ASSERT_EQUAL(size_t(W) * H * 4u, nrm.size());
	CPPUNIT_ASSERT_EQUAL(size_t(W) * H * 4u, orm.size());
	
	// Flat face far from seam (y=2) -> neutral normal (~128, ~128, ~255) and high AO (~255), zero metallic
	const size_t flatIdx = (size_t(2) * W + 8) * 4u;
	CPPUNIT_ASSERT(nrm[flatIdx + 0] >= 124 && nrm[flatIdx + 0] <= 132);
	CPPUNIT_ASSERT(nrm[flatIdx + 1] >= 124 && nrm[flatIdx + 1] <= 132);
	CPPUNIT_ASSERT(nrm[flatIdx + 2] >= 250);
	CPPUNIT_ASSERT(orm[flatIdx + 0] >= 245);
	CPPUNIT_ASSERT_EQUAL(int(0), int(orm[flatIdx + 2]));
	
	// Seam (y=8) -> lower cavity AO than flat brick, opposite Y slopes on y=7 vs y=9
	const size_t seamIdx = (size_t(8) * W + 8) * 4u;
	const size_t aboveIdx = (size_t(7) * W + 8) * 4u;
	const size_t belowIdx = (size_t(9) * W + 8) * 4u;
	CPPUNIT_ASSERT(orm[seamIdx + 0] < orm[flatIdx + 0] - 25);
	CPPUNIT_ASSERT(nrm[aboveIdx + 1] < 120);
	CPPUNIT_ASSERT(nrm[belowIdx + 1] > 136);
	
	// Metal produces non-zero metallic on bright regions and smoother roughness than stone
	std::vector<u8> nrmM, ormM;
	CPPUNIT_ASSERT(generateProceduralNormalAndOrm(rgba.data(), W, H, ProceduralPbrMaterial::Metal, nrmM, ormM));
	CPPUNIT_ASSERT(ormM[flatIdx + 2] > 140);
	CPPUNIT_ASSERT(ormM[flatIdx + 1] < orm[flatIdx + 1] - 60);
	
	// Material::None rejected cleanly
	CPPUNIT_ASSERT(!generateProceduralNormalAndOrm(rgba.data(), W, H, ProceduralPbrMaterial::None, nrmM, ormM));
}

void ProceduralPbrTest::adaptiveRenderScaleByResolutionTest() {
	using arx::sdlgpu::computeEffectiveRenderScale;
	
	// 1080p standard monitor: native 100% sharpness on Cool Laptop & Ultra
	CPPUNIT_ASSERT_EQUAL(100, computeEffectiveRenderScale(1920, 1080, 1, 0));
	CPPUNIT_ASSERT_EQUAL(100, computeEffectiveRenderScale(1920, 1080, 2, 0));
	CPPUNIT_ASSERT_EQUAL(85,  computeEffectiveRenderScale(1920, 1080, 0, 0));
	
	// 1440p QHD
	CPPUNIT_ASSERT_EQUAL(85,  computeEffectiveRenderScale(2560, 1440, 1, 0));
	CPPUNIT_ASSERT_EQUAL(100, computeEffectiveRenderScale(2560, 1440, 2, 0));
	
	// Retina 2940x1912 / 4K: preserves Cool Laptop 72% thermal sweet spot
	CPPUNIT_ASSERT_EQUAL(60,  computeEffectiveRenderScale(2940, 1912, 0, 0));
	CPPUNIT_ASSERT_EQUAL(72,  computeEffectiveRenderScale(2940, 1912, 1, 0));
	CPPUNIT_ASSERT_EQUAL(85,  computeEffectiveRenderScale(2940, 1912, 2, 0));
	
	// Explicit manual scale always respected
	CPPUNIT_ASSERT_EQUAL(100, computeEffectiveRenderScale(2940, 1912, 1, 100));
	CPPUNIT_ASSERT_EQUAL(62,  computeEffectiveRenderScale(1920, 1080, 2, 62));
}
