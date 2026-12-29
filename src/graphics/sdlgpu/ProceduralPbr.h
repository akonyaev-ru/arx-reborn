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

#ifndef ARX_GRAPHICS_SDLGPU_PROCEDURALPBR_H
#define ARX_GRAPHICS_SDLGPU_PROCEDURALPBR_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "platform/Platform.h"

namespace arx::sdlgpu {

enum class ProceduralPbrMaterial : u8 {
	None = 0,       // UI, particles, faces, skin, cloth — never add synthetic relief
	StoneBrick = 1, // Dungeon walls, floors, arches, pillars, caves, crypts
	Wood = 2,       // Planks, beams, barrels, stools, doors, crates, furniture
	Metal = 3,      // Steel armor, chainmail, weapons, shields, grates, locks, iron doors
	WetIce = 4,     // Wet stone, ice, crystal, glass bottles/potions
};

inline std::string toLowerAsciiPbr(std::string_view input) {
	std::string out;
	out.reserve(input.size());
	for(char ch : input) {
		out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return out;
}

/*!
 * Strict whitelist classifier for on-the-fly procedural PBR generation from original
 * Arx Fatalis .pak textures (used only when no external 4x _normal/_orm sidecars exist).
 * Rejects UI, fonts, particles, faces/skin, hair, and soft cloth to avoid noisy specular glare.
 */
inline ProceduralPbrMaterial classifyProceduralPbrMaterial(std::string_view filename) {
	if(filename.empty()) {
		return ProceduralPbrMaterial::None;
	}
	const std::string name = toLowerAsciiPbr(filename);
	auto has = [&](std::string_view needle) {
		return name.find(needle) != std::string::npos;
	};
	
	// Hard blacklist: 2D UI, icons, fonts, cinematics, FX, decals, sky, water/lava (handled analytically)
	if(has("interface/") || has("localisation/") || has("misc/") || has("font")
	   || has("[icon]") || has("_icon") || has("icon_") || has("cursor") || has("menu")
	   || has("cinematic") || has("particle") || has("flare") || has("fire") || has("flame")
	   || has("smoke") || has("spark") || has("magic") || has("spell") || has("halo")
	   || has("blood") || has("decal") || has("shadow") || has("sky") || has("cloud")
	   || has("(water)") || has("[water]") || has("_water") || has("cavewater") || has("gobwater")
	   || has("[lava]") || has("(lava)") || has("lava")
	   || has("(fx)") || has("[fx]") || has("fumet") || has("soup")) {
		return ProceduralPbrMaterial::None;
	}
	
	// Hard blacklist: faces, skin, eyes, hair, flesh, ceramic plates, soft cloth & organic bodies
	if(has("face") || has("head") || has("skin") || has("eye") || has("hair") || has("mouth")
	   || has("beard") || has("hand") || has("body") || has("cloth") || has("robe")
	   || has("dress") || has("shirt") || has("tunic") || has("pants") || has("cloak")
	   || has("cape") || has("carpet") || has("rug") || has("tapestry") || has("banner")
	   || has("flag") || has("fur") || has("feather") || has("leaf") || has("leaves")
	   || has("grass") || has("plant") || has("spider") || has("rat") || has("zombie")
	   || has("lich") || has("chicken") || has("pig") || has("food") || has("bread")
	   || has("meat") || has("cheese") || has("apple") || has("carrot") || has("scroll")
	   || has("paper") || has("parchment") || has("book") || has("note")
	   || has("(flesh)") || has("[flesh]") || has("item_plate")) {
		return ProceduralPbrMaterial::None;
	}
	
	// Step 1: Authoritative Arkane material tags embedded in Arx Fatalis texture names
	if(has("[metal]") || has("(metal)") || has("[iron]") || has("(iron)")
	   || has("[rusty]") || has("(rusty)") || has("[weapon]") || has("(weapon)")) {
		return ProceduralPbrMaterial::Metal;
	}
	if(has("[ice]") || has("(ice)")) {
		return ProceduralPbrMaterial::WetIce;
	}
	if(has("[wood]") || has("(wood)")) {
		return ProceduralPbrMaterial::Wood;
	}
	if(has("[stone]") || has("(stone)") || has("[rock]") || has("(rock)")) {
		return ProceduralPbrMaterial::StoneBrick;
	}
	
	// Step 2: Whitelist for untagged Metals (weapons, armor, chainmail, iron doors, grates, gold, keys)
	if(has("_metal") || has("metal_") || has("iron") || has("steel") || has("gold")
	   || has("silver") || has("brass") || has("copper") || has("bronze")
	   || has("armor") || has("armour") || has("helmet") || has("_helm") || has("chain")
	   || has("mail") || has("plate_armor") || has("shield") || has("sword")
	   || has("dagger") || has("sabre") || has("axe") || has("mace") || has("blade")
	   || has("grate") || has("grid") || has("gate") || has("portcullis")
	   || has("lockpick") || has("_lock") || has("key") || has("anvil")
	   || has("chest_metal") || has("fullmetal")) {
		return ProceduralPbrMaterial::Metal;
	}
	
	// Exclude remaining NPC textures that are not explicitly armor/metal
	if(has("npc_") || has("/npc/") || has("hero_")) {
		return ProceduralPbrMaterial::None;
	}
	
	// Whitelist 2: Wet stone / ice / crystal / glass
	if(has("[ice]") || has("_ice") || has("ice_") || has("wet stone") || has("wet_stone")
	   || has("crystal") || has("gem") || has("glass") || has("bottle") || has("potion")) {
		return ProceduralPbrMaterial::WetIce;
	}
	
	// Whitelist 3: Wood (planks, beams, barrels, stools, doors, crates, bows, torches)
	if(has("[wood]") || has("wood") || has("plank") || has("beam") || has("barrel")
	   || has("crate") || has("chest") || has("table") || has("chair") || has("stool")
	   || has("door") || has("shelf") || has("bed") || has("ladder") || has("log")
	   || has("bark") || has("tree") || has("bow") || has("staff") || has("club")
	   || has("torch") || has("box")) {
		return ProceduralPbrMaterial::Wood;
	}
	
	// Whitelist 4: Architectural stone, brick, dungeon walls, floors, caves, crypts, ground
	if(has("[stone]") || has("[rock]") || has("stone") || has("brick") || has("wall")
	   || has("floor") || has("pave") || has("cobble") || has("rock") || has("cave")
	   || has("crypt") || has("dungeon") || has("tile") || has("marble") || has("pillar")
	   || has("column") || has("arch") || has("stair") || has("step") || has("bridge")
	   || has("temple") || has("ruin") || has("castle") || has("citadel") || has("fort")
	   || has("ground") || has("earth") || has("dirt") || has("mud") || has("gravel")
	   || has("l0_") || has("l1_") || has("l2_") || has("l3_") || has("l4_")
	   || has("l5_") || has("l6_") || has("l7_") || has("l8_") || has("human_")
	   || has("goblin_") || has("dwarf_") || has("troll_") || has("snake_") || has("ylside_")) {
		return ProceduralPbrMaterial::StoneBrick;
	}
	
	return ProceduralPbrMaterial::None;
}

/*!
 * Computes DPI/resolution-aware 3D render scale when user selects Auto (configuredScale == 0).
 * Preserves native 100% sharpness on 1080p/720p displays while keeping Cool Laptop 72% on Retina/4K.
 */
inline int computeEffectiveRenderScale(u32 pixelWidth, u32 pixelHeight,
                                       int remasterQuality, int configuredScale) noexcept {
	if(configuredScale >= 50) {
		return std::clamp(configuredScale, 50, 100);
	}
	const u32 maxDim = std::max(pixelWidth, pixelHeight);
	const int q = std::clamp(remasterQuality, 0, 2);
	if(maxDim <= 1920u) {
		return (q == 0) ? 85 : 100;
	}
	if(maxDim <= 2560u) {
		static constexpr int kQhd[3] = { 72, 85, 100 };
		return kQhd[q];
	}
	// Retina / 4K (> 2560px, e.g. 2940x1912 MacBook Air or 3840x2160)
	static constexpr int kRetina[3] = { 60, 72, 85 };
	return kRetina[q];
}

/*!
 * Synthesizes clean, denoised tangent-space Normal (OpenGL +Y) and ORM (R=AO, G=Roughness, B=Metallic)
 * RGBA8 maps directly from an RGBA8 albedo texture (typically 64..256px from original .pak).
 * Uses a 3x3 binomial pre-filter before Scharr gradients to suppress 2002 JPEG/BMP pixel noise.
 */
inline bool generateProceduralNormalAndOrm(const u8 * rgba, u32 width, u32 height,
                                           ProceduralPbrMaterial material,
                                           std::vector<u8> & outNormalRgba,
                                           std::vector<u8> & outOrmRgba) {
	if(!rgba || width < 4u || height < 4u || width > 1024u || height > 1024u
	   || material == ProceduralPbrMaterial::None) {
		return false;
	}
	
	const size_t pixelCount = size_t(width) * size_t(height);
	std::vector<float> lum(pixelCount);
	std::vector<float> alphaMask(pixelCount);
	
	for(size_t i = 0; i < pixelCount; ++i) {
		const float r = float(rgba[i * 4u + 0u]) * (1.f / 255.f);
		const float g = float(rgba[i * 4u + 1u]) * (1.f / 255.f);
		const float b = float(rgba[i * 4u + 2u]) * (1.f / 255.f);
		const float a = float(rgba[i * 4u + 3u]) * (1.f / 255.f);
		lum[i] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
		alphaMask[i] = a;
	}
	
	auto sampleWrap = [&](const std::vector<float> & buf, int x, int y) noexcept -> float {
		const int wx = ((x % int(width)) + int(width)) % int(width);
		const int wy = ((y % int(height)) + int(height)) % int(height);
		return buf[size_t(wy) * size_t(width) + size_t(wx)];
	};
	
	// Pass 1: 3x3 binomial pre-smooth to kill single-pixel compression noise while keeping seams sharp
	std::vector<float> smooth(pixelCount);
	for(u32 y = 0; y < height; ++y) {
		for(u32 x = 0; x < width; ++x) {
			const int ix = int(x);
			const int iy = int(y);
			const float c =
				(sampleWrap(lum, ix - 1, iy - 1) + 2.f * sampleWrap(lum, ix, iy - 1) + sampleWrap(lum, ix + 1, iy - 1) +
				 2.f * sampleWrap(lum, ix - 1, iy) + 4.f * sampleWrap(lum, ix, iy) + 2.f * sampleWrap(lum, ix + 1, iy) +
				 sampleWrap(lum, ix - 1, iy + 1) + 2.f * sampleWrap(lum, ix, iy + 1) + sampleWrap(lum, ix + 1, iy + 1))
				* (1.f / 16.f);
			smooth[size_t(y) * size_t(width) + size_t(x)] = c;
		}
	}
	
	// Pass 2: broader 5-tap local mean for mortar/crevice cavity AO
	std::vector<float> broad(pixelCount);
	for(u32 y = 0; y < height; ++y) {
		for(u32 x = 0; x < width; ++x) {
			const int ix = int(x);
			const int iy = int(y);
			const float avg = (
				sampleWrap(smooth, ix, iy) * 2.f +
				sampleWrap(smooth, ix - 2, iy) + sampleWrap(smooth, ix + 2, iy) +
				sampleWrap(smooth, ix, iy - 2) + sampleWrap(smooth, ix, iy + 2) +
				sampleWrap(smooth, ix - 2, iy - 2) + sampleWrap(smooth, ix + 2, iy - 2) +
				sampleWrap(smooth, ix - 2, iy + 2) + sampleWrap(smooth, ix + 2, iy + 2)
			) * (1.f / 10.f);
			broad[size_t(y) * size_t(width) + size_t(x)] = avg;
		}
	}
	
	float normalStrength = 1.15f;
	float baseRough = 0.84f;
	float roughSpan = 0.14f;
	float aoGain = 1.45f;
	float baseMetal = 0.0f;
	
	switch(material) {
		case ProceduralPbrMaterial::StoneBrick:
			normalStrength = 1.35f;
			baseRough = 0.84f;
			roughSpan = 0.14f;
			aoGain = 1.65f;
			baseMetal = 0.0f;
			break;
		case ProceduralPbrMaterial::Wood:
			normalStrength = 1.05f;
			baseRough = 0.80f;
			roughSpan = 0.14f;
			aoGain = 1.35f;
			baseMetal = 0.0f;
			break;
		case ProceduralPbrMaterial::Metal:
			normalStrength = 1.15f;
			baseRough = 0.44f;
			roughSpan = 0.18f;
			aoGain = 1.25f;
			baseMetal = 0.74f;
			break;
		case ProceduralPbrMaterial::WetIce:
			normalStrength = 0.80f;
			baseRough = 0.28f;
			roughSpan = 0.14f;
			aoGain = 0.90f;
			baseMetal = 0.0f;
			break;
		case ProceduralPbrMaterial::None:
			return false;
	}
	
	outNormalRgba.resize(pixelCount * 4u);
	outOrmRgba.resize(pixelCount * 4u);
	
	for(u32 y = 0; y < height; ++y) {
		for(u32 x = 0; x < width; ++x) {
			const size_t idx = size_t(y) * size_t(width) + size_t(x);
			const int ix = int(x);
			const int iy = int(y);
			
			const float a = alphaMask[idx];
			// Suppress normal perturbation on cutout edges (grates/bars) to prevent edge halos
			const float edgeGate = (a > 0.5f) ? 1.f : 0.f;
			
			// Scharr 3x3 gradient on denoised luminance
			const float tl = sampleWrap(smooth, ix - 1, iy - 1);
			const float tc = sampleWrap(smooth, ix,     iy - 1);
			const float tr = sampleWrap(smooth, ix + 1, iy - 1);
			const float ml = sampleWrap(smooth, ix - 1, iy);
			const float mr = sampleWrap(smooth, ix + 1, iy);
			const float bl = sampleWrap(smooth, ix - 1, iy + 1);
			const float bc = sampleWrap(smooth, ix,     iy + 1);
			const float br = sampleWrap(smooth, ix + 1, iy + 1);
			
			const float gx = ((tr - tl) * 3.f + (mr - ml) * 10.f + (br - bl) * 3.f) * (1.f / 16.f);
			const float gy = ((bl - tl) * 3.f + (bc - tc) * 10.f + (br - tr) * 3.f) * (1.f / 16.f);
			
			// Tangent-space normal matching arx_legacy.frag cotangentFrame (+Y flipped vs image top-down)
			float nx = -gx * normalStrength * edgeGate;
			float ny =  gy * normalStrength * edgeGate;
			float nz = 1.f;
			const float invLen = 1.f / std::sqrt(nx * nx + ny * ny + nz * nz);
			nx *= invLen;
			ny *= invLen;
			nz *= invLen;
			
			outNormalRgba[idx * 4u + 0u] = u8(std::clamp(std::lround((nx * 0.5f + 0.5f) * 255.f), 0L, 255L));
			outNormalRgba[idx * 4u + 1u] = u8(std::clamp(std::lround((ny * 0.5f + 0.5f) * 255.f), 0L, 255L));
			outNormalRgba[idx * 4u + 2u] = u8(std::clamp(std::lround((nz * 0.5f + 0.5f) * 255.f), 0L, 255L));
			outNormalRgba[idx * 4u + 3u] = 255u;
			
			// Cavity AO + roughness + rust-aware metallic
			const float L = smooth[idx];
			const float cavity = std::max(0.f, broad[idx] - L);
			const float ao = std::clamp(1.f - cavity * aoGain, 0.48f, 1.f);
			
			// Darker crevices are rougher; raised worn highlights are slightly smoother
			const float rough = std::clamp(baseRough + cavity * 1.15f - (L - broad[idx]) * roughSpan, 0.16f, 0.96f);
			
			float metal = baseMetal;
			if(material == ProceduralPbrMaterial::Metal) {
				// Keep dark rust/grime crevices lower metallic so iron looks aged, not chrome-dipped
				const float cleanMask = std::clamp((L - 0.10f) * 2.4f, 0.f, 1.f);
				metal = std::clamp(0.24f + (baseMetal - 0.24f) * cleanMask - cavity * 0.8f, 0.18f, 0.88f);
			}
			
			outOrmRgba[idx * 4u + 0u] = u8(std::clamp(std::lround(ao * 255.f), 0L, 255L));
			outOrmRgba[idx * 4u + 1u] = u8(std::clamp(std::lround(rough * 255.f), 0L, 255L));
			outOrmRgba[idx * 4u + 2u] = u8(std::clamp(std::lround(metal * 255.f), 0L, 255L));
			outOrmRgba[idx * 4u + 3u] = 255u;
		}
	}
	
	return true;
}

} // namespace arx::sdlgpu

#endif // ARX_GRAPHICS_SDLGPU_PROCEDURALPBR_H
