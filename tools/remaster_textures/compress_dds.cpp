// Copyright 2026 Arx Reborn Contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Standalone multi-threaded BC7 / BC5 / BC1 DX10 .dds mipchain baker for mods/remaster/.
// - Albedo / 2D textures (divisible by 4): BC7 Mode 6 (full 8-bit RGBA endpoints + 16-step weights)
//   with gamma-correct sRGB mipchain (DXGI_FORMAT_BC7_UNORM_SRGB / BC7_UNORM).
// - *_normal.png: capped to <= 1024 px, vector-renormalized mipchain -> DXGI_FORMAT_BC5_UNORM.
// - *_orm.png: capped to <= min(max(dim/2, 128), 1024), linear mipchain -> DXGI_FORMAT_BC1_UNORM.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "graphics/image/stb_image.h"

namespace fs = std::filesystem;

namespace {

enum class MapKind {
	Albedo3D,
	Albedo2D,
	Normal,
	Orm,
};

constexpr uint32_t kDxgiBc1Unorm = 71u;
constexpr uint32_t kDxgiBc5Unorm = 83u;
constexpr uint32_t kDxgiBc7Unorm = 98u;
constexpr uint32_t kDxgiBc7UnormSrgb = 99u;

static float g_srgbToLinLut[256];

void initSrgbLut() {
	for(int i = 0; i < 256; i++) {
		float v = float(i) * (1.f / 255.f);
		g_srgbToLinLut[i] = (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
	}
}

uint8_t linearToSrgbByte(float lin) {
	float v = std::clamp(lin, 0.f, 1.f);
	float s = (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * std::pow(v, 1.f / 2.4f) - 0.055f);
	return uint8_t(std::clamp(int(std::lround(s * 255.f)), 0, 255));
}

uint8_t floatToUnormByte(float v) {
	return uint8_t(std::clamp(int(std::lround(v * 255.f)), 0, 255));
}

struct RgbaImage {
	uint32_t w = 0;
	uint32_t h = 0;
	std::vector<uint8_t> px; // w * h * 4
};

RgbaImage downsampleBox(const RgbaImage & src, uint32_t dstW, uint32_t dstH, MapKind kind) {
	RgbaImage dst;
	dst.w = std::max<uint32_t>(1u, dstW);
	dst.h = std::max<uint32_t>(1u, dstH);
	dst.px.resize(size_t(dst.w) * size_t(dst.h) * 4u);

	const bool isSrgb = (kind == MapKind::Albedo3D);
	const bool isNormal = (kind == MapKind::Normal);

	for(uint32_t y = 0; y < dst.h; y++) {
		const uint32_t sy0 = (y * src.h) / dst.h;
		const uint32_t sy1 = std::max(sy0 + 1u, std::min(src.h, ((y + 1u) * src.h) / dst.h));
		for(uint32_t x = 0; x < dst.w; x++) {
			const uint32_t sx0 = (x * src.w) / dst.w;
			const uint32_t sx1 = std::max(sx0 + 1u, std::min(src.w, ((x + 1u) * src.w) / dst.w));

			uint8_t * out = dst.px.data() + (size_t(y) * size_t(dst.w) + size_t(x)) * 4u;
			float cnt = 0.f;

			if(isNormal) {
				float nx = 0.f, ny = 0.f, nz = 0.f;
				for(uint32_t sy = sy0; sy < sy1; sy++) {
					const uint8_t * row = src.px.data() + (size_t(sy) * size_t(src.w) + size_t(sx0)) * 4u;
					for(uint32_t sx = sx0; sx < sx1; sx++, row += 4) {
						nx += (float(row[0]) * (2.f / 255.f) - 1.f);
						ny += (float(row[1]) * (2.f / 255.f) - 1.f);
						nz += (float(row[2]) * (2.f / 255.f) - 1.f);
						cnt += 1.f;
					}
				}
				float len = std::sqrt(nx * nx + ny * ny + nz * nz);
				if(len > 1e-5f) {
					nx /= len; ny /= len; nz /= len;
				} else {
					nx = 0.f; ny = 0.f; nz = 1.f;
				}
				out[0] = floatToUnormByte(nx * 0.5f + 0.5f);
				out[1] = floatToUnormByte(ny * 0.5f + 0.5f);
				out[2] = floatToUnormByte(nz * 0.5f + 0.5f);
				out[3] = 255u;
			} else if(isSrgb) {
				float r = 0.f, g = 0.f, b = 0.f, a = 0.f, wRgb = 0.f;
				for(uint32_t sy = sy0; sy < sy1; sy++) {
					const uint8_t * row = src.px.data() + (size_t(sy) * size_t(src.w) + size_t(sx0)) * 4u;
					for(uint32_t sx = sx0; sx < sx1; sx++, row += 4) {
						float af = float(row[3]) * (1.f / 255.f);
						float w = std::max(af, 0.02f);
						r += g_srgbToLinLut[row[0]] * w;
						g += g_srgbToLinLut[row[1]] * w;
						b += g_srgbToLinLut[row[2]] * w;
						wRgb += w;
						a += af;
						cnt += 1.f;
					}
				}
				float invW = 1.f / std::max(wRgb, 1e-6f);
				out[0] = linearToSrgbByte(r * invW);
				out[1] = linearToSrgbByte(g * invW);
				out[2] = linearToSrgbByte(b * invW);
				out[3] = floatToUnormByte(a / std::max(cnt, 1.f));
			} else {
				uint32_t acc[4] = { 0, 0, 0, 0 };
				uint32_t icnt = 0;
				for(uint32_t sy = sy0; sy < sy1; sy++) {
					const uint8_t * row = src.px.data() + (size_t(sy) * size_t(src.w) + size_t(sx0)) * 4u;
					for(uint32_t sx = sx0; sx < sx1; sx++, row += 4) {
						acc[0] += row[0];
						acc[1] += row[1];
						acc[2] += row[2];
						acc[3] += row[3];
						icnt++;
					}
				}
				const uint32_t half = icnt >> 1u;
				out[0] = uint8_t((acc[0] + half) / icnt);
				out[1] = uint8_t((acc[1] + half) / icnt);
				out[2] = uint8_t((acc[2] + half) / icnt);
				out[3] = uint8_t((acc[3] + half) / icnt);
			}
		}
	}
	return dst;
}

inline void fetchBlock4x4(const RgbaImage & img, uint32_t bx, uint32_t by, uint8_t block[16][4]) {
	const uint32_t x0 = bx * 4u;
	const uint32_t y0 = by * 4u;
	for(uint32_t dy = 0; dy < 4u; dy++) {
		const uint32_t sy = std::min(y0 + dy, img.h - 1u);
		for(uint32_t dx = 0; dx < 4u; dx++) {
			const uint32_t sx = std::min(x0 + dx, img.w - 1u);
			const uint8_t * src = img.px.data() + (size_t(sy) * size_t(img.w) + size_t(sx)) * 4u;
			uint8_t * dst = block[dy * 4u + dx];
			dst[0] = src[0];
			dst[1] = src[1];
			dst[2] = src[2];
			dst[3] = src[3];
		}
	}
}

// ============================================================================
// BC4 / BC5 Encoder (exact 8-level linear interpolation with endpoint refinement)
// ============================================================================
void encodeBc4Channel(const uint8_t vals[16], uint8_t out8[8]) {
	uint8_t mn = 255u, mx = 0u;
	for(int i = 0; i < 16; i++) {
		mn = std::min(mn, vals[i]);
		mx = std::max(mx, vals[i]);
	}
	if(mn == mx) {
		out8[0] = mx;
		out8[1] = mn;
		std::memset(out8 + 2, 0, 6);
		return;
	}

	auto evalEndpoints = [&](uint8_t c0, uint8_t c1, uint8_t bestIdx[16]) -> uint32_t {
		int pal[8];
		pal[0] = c0;
		pal[1] = c1;
		for(int k = 1; k <= 6; k++) {
			pal[k + 1] = ((7 - k) * int(c0) + k * int(c1) + 3) / 7;
		}
		uint32_t err = 0;
		for(int i = 0; i < 16; i++) {
			int v = vals[i];
			int bi = 0;
			int bd = std::abs(v - pal[0]);
			for(int k = 1; k < 8; k++) {
				int d = std::abs(v - pal[k]);
				if(d < bd) {
					bd = d;
					bi = k;
				}
			}
			bestIdx[i] = uint8_t(bi);
			err += uint32_t(bd * bd);
		}
		return err;
	};

	uint8_t bestC0 = mx, bestC1 = mn;
	uint8_t bestIdx[16];
	uint32_t bestErr = evalEndpoints(bestC0, bestC1, bestIdx);

	// Small local endpoint search around [mx, mn] reduces quantization error on smooth normal gradients
	if(bestErr > 0) {
		uint8_t candIdx[16];
		for(int d0 = -2; d0 <= 2; d0++) {
			int c0 = std::clamp(int(mx) + d0, 1, 255);
			for(int d1 = -2; d1 <= 2; d1++) {
				int c1 = std::clamp(int(mn) + d1, 0, c0 - 1);
				uint32_t err = evalEndpoints(uint8_t(c0), uint8_t(c1), candIdx);
				if(err < bestErr) {
					bestErr = err;
					bestC0 = uint8_t(c0);
					bestC1 = uint8_t(c1);
					std::memcpy(bestIdx, candIdx, 16);
				}
			}
		}
	}

	out8[0] = bestC0;
	out8[1] = bestC1;
	uint64_t bits = 0;
	for(int i = 0; i < 16; i++) {
		bits |= (uint64_t(bestIdx[i] & 7u) << (i * 3));
	}
	for(int b = 0; b < 6; b++) {
		out8[2 + b] = uint8_t((bits >> (b * 8)) & 0xFFu);
	}
}

void encodeBc5Mip(const RgbaImage & img, std::vector<uint8_t> & dst) {
	const uint32_t bw = std::max<uint32_t>(1u, (img.w + 3u) / 4u);
	const uint32_t bh = std::max<uint32_t>(1u, (img.h + 3u) / 4u);
	const size_t base = dst.size();
	dst.resize(base + size_t(bw) * size_t(bh) * 16u);

	uint8_t block[16][4];
	uint8_t chR[16], chG[16];
	for(uint32_t by = 0; by < bh; by++) {
		for(uint32_t bx = 0; bx < bw; bx++) {
			fetchBlock4x4(img, bx, by, block);
			for(int i = 0; i < 16; i++) {
				chR[i] = block[i][0];
				chG[i] = block[i][1];
			}
			uint8_t * out = dst.data() + base + (size_t(by) * size_t(bw) + size_t(bx)) * 16u;
			encodeBc4Channel(chR, out);
			encodeBc4Channel(chG, out + 8);
		}
	}
}

// ============================================================================
// BC1 Encoder (PCA principal axis + least-squares refinement for _orm maps)
// ============================================================================
uint16_t packRgb565(int r, int g, int b) {
	uint16_t r5 = uint16_t(std::clamp((r * 31 + 127) / 255, 0, 31));
	uint16_t g6 = uint16_t(std::clamp((g * 63 + 127) / 255, 0, 63));
	uint16_t b5 = uint16_t(std::clamp((b * 31 + 127) / 255, 0, 31));
	return uint16_t((r5 << 11) | (g6 << 5) | b5);
}

void unpackRgb565(uint16_t c, int rgb[3]) {
	int r5 = (c >> 11) & 31;
	int g6 = (c >> 5) & 63;
	int b5 = c & 31;
	rgb[0] = (r5 << 3) | (r5 >> 2);
	rgb[1] = (g6 << 2) | (g6 >> 4);
	rgb[2] = (b5 << 3) | (b5 >> 2);
}

void encodeBc1Block(const uint8_t block[16][4], uint8_t out8[8]) {
	float mean[3] = { 0.f, 0.f, 0.f };
	bool allSame = true;
	for(int i = 0; i < 16; i++) {
		mean[0] += float(block[i][0]);
		mean[1] += float(block[i][1]);
		mean[2] += float(block[i][2]);
		if(block[i][0] != block[0][0] || block[i][1] != block[0][1] || block[i][2] != block[0][2]) {
			allSame = false;
		}
	}
	if(allSame) {
		uint16_t c = packRgb565(block[0][0], block[0][1], block[0][2]);
		out8[0] = uint8_t(c & 0xFFu);
		out8[1] = uint8_t(c >> 8);
		out8[2] = out8[0];
		out8[3] = out8[1];
		std::memset(out8 + 4, 0, 4);
		return;
	}
	mean[0] *= (1.f / 16.f);
	mean[1] *= (1.f / 16.f);
	mean[2] *= (1.f / 16.f);

	float cov[6] = { 0, 0, 0, 0, 0, 0 }; // xx, xy, xz, yy, yz, zz
	for(int i = 0; i < 16; i++) {
		float dx = float(block[i][0]) - mean[0];
		float dy = float(block[i][1]) - mean[1];
		float dz = float(block[i][2]) - mean[2];
		cov[0] += dx * dx; cov[1] += dx * dy; cov[2] += dx * dz;
		cov[3] += dy * dy; cov[4] += dy * dz; cov[5] += dz * dz;
	}

	float axis[3] = { 1.f, 1.f, 1.f };
	for(int it = 0; it < 5; it++) {
		float nx = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2];
		float ny = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2];
		float nz = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
		float len = std::sqrt(nx * nx + ny * ny + nz * nz);
		if(len < 1e-5f) break;
		axis[0] = nx / len; axis[1] = ny / len; axis[2] = nz / len;
	}

	float minP = 1e9f, maxP = -1e9f;
	int minIdx = 0, maxIdx = 0;
	for(int i = 0; i < 16; i++) {
		float p = (float(block[i][0]) - mean[0]) * axis[0]
		        + (float(block[i][1]) - mean[1]) * axis[1]
		        + (float(block[i][2]) - mean[2]) * axis[2];
		if(p < minP) { minP = p; minIdx = i; }
		if(p > maxP) { maxP = p; maxIdx = i; }
	}

	float e0[3] = { float(block[maxIdx][0]), float(block[maxIdx][1]), float(block[maxIdx][2]) };
	float e1[3] = { float(block[minIdx][0]), float(block[minIdx][1]), float(block[minIdx][2]) };

	// 2 rounds of least-squares endpoint refinement
	static const float kW[4] = { 0.f, 1.f, 1.f / 3.f, 2.f / 3.f };
	for(int iter = 0; iter < 2; iter++) {
		float dVec[3] = { e1[0] - e0[0], e1[1] - e0[1], e1[2] - e0[2] };
		float dLen2 = dVec[0] * dVec[0] + dVec[1] * dVec[1] + dVec[2] * dVec[2];
		if(dLen2 < 1e-3f) break;
		float sAA = 0.f, sAB = 0.f, sBB = 0.f;
		float sAX[3] = { 0, 0, 0 }, sBX[3] = { 0, 0, 0 };
		for(int i = 0; i < 16; i++) {
			float t = ((float(block[i][0]) - e0[0]) * dVec[0]
			         + (float(block[i][1]) - e0[1]) * dVec[1]
			         + (float(block[i][2]) - e0[2]) * dVec[2]) / dLen2;
			int q = std::clamp(int(std::lround(t * 3.f)), 0, 3);
			static const int kMap[4] = { 0, 2, 3, 1 };
			float b = kW[kMap[q]];
			float a = 1.f - b;
			sAA += a * a; sAB += a * b; sBB += b * b;
			for(int c = 0; c < 3; c++) {
				sAX[c] += a * float(block[i][c]);
				sBX[c] += b * float(block[i][c]);
			}
		}
		float det = sAA * sBB - sAB * sAB;
		if(std::abs(det) > 1e-4f) {
			float invDet = 1.f / det;
			for(int c = 0; c < 3; c++) {
				e0[c] = std::clamp((sBB * sAX[c] - sAB * sBX[c]) * invDet, 0.f, 255.f);
				e1[c] = std::clamp((sAA * sBX[c] - sAB * sAX[c]) * invDet, 0.f, 255.f);
			}
		}
	}

	uint16_t c0 = packRgb565(int(std::lround(e0[0])), int(std::lround(e0[1])), int(std::lround(e0[2])));
	uint16_t c1 = packRgb565(int(std::lround(e1[0])), int(std::lround(e1[1])), int(std::lround(e1[2])));
	if(c0 == c1) {
		out8[0] = uint8_t(c0 & 0xFFu);
		out8[1] = uint8_t(c0 >> 8);
		out8[2] = out8[0];
		out8[3] = out8[1];
		std::memset(out8 + 4, 0, 4);
		return;
	}
	if(c0 < c1) {
		std::swap(c0, c1);
	}

	int pal[4][3];
	unpackRgb565(c0, pal[0]);
	unpackRgb565(c1, pal[1]);
	for(int ch = 0; ch < 3; ch++) {
		pal[2][ch] = (2 * pal[0][ch] + pal[1][ch] + 1) / 3;
		pal[3][ch] = (pal[0][ch] + 2 * pal[1][ch] + 1) / 3;
	}

	uint32_t idxBits = 0;
	for(int i = 0; i < 16; i++) {
		int bestK = 0;
		int bestErr = 1 << 30;
		for(int k = 0; k < 4; k++) {
			int dr = int(block[i][0]) - pal[k][0];
			int dg = int(block[i][1]) - pal[k][1];
			int db = int(block[i][2]) - pal[k][2];
			int err = dr * dr + dg * dg + db * db;
			if(err < bestErr) {
				bestErr = err;
				bestK = k;
			}
		}
		idxBits |= (uint32_t(bestK) << (i * 2));
	}

	out8[0] = uint8_t(c0 & 0xFFu);
	out8[1] = uint8_t(c0 >> 8);
	out8[2] = uint8_t(c1 & 0xFFu);
	out8[3] = uint8_t(c1 >> 8);
	out8[4] = uint8_t(idxBits & 0xFFu);
	out8[5] = uint8_t((idxBits >> 8) & 0xFFu);
	out8[6] = uint8_t((idxBits >> 16) & 0xFFu);
	out8[7] = uint8_t((idxBits >> 24) & 0xFFu);
}

void encodeBc1Mip(const RgbaImage & img, std::vector<uint8_t> & dst) {
	const uint32_t bw = std::max<uint32_t>(1u, (img.w + 3u) / 4u);
	const uint32_t bh = std::max<uint32_t>(1u, (img.h + 3u) / 4u);
	const size_t base = dst.size();
	dst.resize(base + size_t(bw) * size_t(bh) * 8u);

	uint8_t block[16][4];
	for(uint32_t by = 0; by < bh; by++) {
		for(uint32_t bx = 0; bx < bw; bx++) {
			fetchBlock4x4(img, bx, by, block);
			uint8_t * out = dst.data() + base + (size_t(by) * size_t(bw) + size_t(bx)) * 8u;
			encodeBc1Block(block, out);
		}
	}
}

// ============================================================================
// BC7 Mode 6 Encoder (4D RGBA PCA + least-squares + optimal p-bit search)
// Spec: 7-bit mode header 0b1000000, R0(7),R1(7),G0(7),G1(7),B0(7),B1(7),A0(7),A1(7),
// P0(1), P1(1), idx[0](3), idx[1..15](4*15) = 128 bits.
// ============================================================================
struct BitWriter128 {
	uint64_t lo = 0;
	uint64_t hi = 0;
	int pos = 0;

	void write(uint32_t val, int nbits) {
		uint64_t v = uint64_t(val) & ((uint64_t(1) << nbits) - 1u);
		if(pos < 64) {
			lo |= (v << pos);
			if(pos + nbits > 64) {
				hi |= (v >> (64 - pos));
			}
		} else {
			hi |= (v << (pos - 64));
		}
		pos += nbits;
	}

	void store(uint8_t out16[16]) const {
		std::memcpy(out16, &lo, 8);
		std::memcpy(out16 + 8, &hi, 8);
	}
};

static constexpr int kBc7Weights4[16] = {
	0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64
};

void encodeBc7Mode6Block(const uint8_t block[16][4], uint8_t out16[16]) {
	bool allSame = true;
	for(int i = 1; i < 16; i++) {
		if(std::memcmp(block[i], block[0], 4) != 0) {
			allSame = false;
			break;
		}
	}

	float e0f[4], e1f[4];
	if(allSame) {
		for(int c = 0; c < 4; c++) {
			e0f[c] = float(block[0][c]);
			e1f[c] = float(block[0][c]);
		}
	} else {
		float mean[4] = { 0, 0, 0, 0 };
		uint8_t mn[4] = { 255, 255, 255, 255 };
		uint8_t mx[4] = { 0, 0, 0, 0 };
		for(int i = 0; i < 16; i++) {
			for(int c = 0; c < 4; c++) {
				mean[c] += float(block[i][c]);
				mn[c] = std::min(mn[c], block[i][c]);
				mx[c] = std::max(mx[c], block[i][c]);
			}
		}
		for(int c = 0; c < 4; c++) mean[c] *= (1.f / 16.f);

		float cov[4][4] = { };
		for(int i = 0; i < 16; i++) {
			float d[4] = {
				float(block[i][0]) - mean[0],
				float(block[i][1]) - mean[1],
				float(block[i][2]) - mean[2],
				float(block[i][3]) - mean[3],
			};
			for(int r = 0; r < 4; r++) {
				for(int k = 0; k < 4; k++) {
					cov[r][k] += d[r] * d[k];
				}
			}
		}

		float axis[4] = {
			float(mx[0] - mn[0]) + 0.1f,
			float(mx[1] - mn[1]) + 0.1f,
			float(mx[2] - mn[2]) + 0.1f,
			float(mx[3] - mn[3]) + 0.1f,
		};
		for(int it = 0; it < 5; it++) {
			float nxt[4] = { 0, 0, 0, 0 };
			for(int r = 0; r < 4; r++) {
				for(int k = 0; k < 4; k++) {
					nxt[r] += cov[r][k] * axis[k];
				}
			}
			float len = std::sqrt(nxt[0] * nxt[0] + nxt[1] * nxt[1] + nxt[2] * nxt[2] + nxt[3] * nxt[3]);
			if(len < 1e-5f) break;
			for(int r = 0; r < 4; r++) axis[r] = nxt[r] / len;
		}

		float minT = 1e9f, maxT = -1e9f;
		for(int i = 0; i < 16; i++) {
			float t = 0.f;
			for(int c = 0; c < 4; c++) t += (float(block[i][c]) - mean[c]) * axis[c];
			minT = std::min(minT, t);
			maxT = std::max(maxT, t);
		}
		for(int c = 0; c < 4; c++) {
			e0f[c] = std::clamp(mean[c] + axis[c] * minT, 0.f, 255.f);
			e1f[c] = std::clamp(mean[c] + axis[c] * maxT, 0.f, 255.f);
		}

		// 2 rounds of 4D least-squares endpoint refinement using 16-level weights
		for(int iter = 0; iter < 2; iter++) {
			float dv[4] = { e1f[0] - e0f[0], e1f[1] - e0f[1], e1f[2] - e0f[2], e1f[3] - e0f[3] };
			float dLen2 = dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] + dv[3] * dv[3];
			if(dLen2 < 1e-3f) break;

			float sAA = 0.f, sAB = 0.f, sBB = 0.f;
			float sAX[4] = { 0, 0, 0, 0 }, sBX[4] = { 0, 0, 0, 0 };
			for(int i = 0; i < 16; i++) {
				float dotP = 0.f;
				for(int c = 0; c < 4; c++) dotP += (float(block[i][c]) - e0f[c]) * dv[c];
				int idx = std::clamp(int(std::lround((dotP / dLen2) * 15.f)), 0, 15);
				float b = float(kBc7Weights4[idx]) * (1.f / 64.f);
				float a = 1.f - b;
				sAA += a * a; sAB += a * b; sBB += b * b;
				for(int c = 0; c < 4; c++) {
					sAX[c] += a * float(block[i][c]);
					sBX[c] += b * float(block[i][c]);
				}
			}
			float det = sAA * sBB - sAB * sAB;
			if(std::abs(det) > 1e-4f) {
				float invDet = 1.f / det;
				for(int c = 0; c < 4; c++) {
					e0f[c] = std::clamp((sBB * sAX[c] - sAB * sBX[c]) * invDet, 0.f, 255.f);
					e1f[c] = std::clamp((sAA * sBX[c] - sAB * sAX[c]) * invDet, 0.f, 255.f);
				}
			}
		}
	}

	// Evaluate all 4 (p0, p1) in {0, 1}x{0, 1} pairs and pick minimum squared RGBA error
	uint32_t bestErr = 0xFFFFFFFFu;
	uint8_t bestQ0[4] = { 0, 0, 0, 0 };
	uint8_t bestQ1[4] = { 0, 0, 0, 0 };
	uint8_t bestP0 = 0, bestP1 = 0;
	uint8_t bestIdx[16] = { };

	for(int p0 = 0; p0 <= 1; p0++) {
		uint8_t q0[4];
		int ep0[4];
		for(int c = 0; c < 4; c++) {
			int q = std::clamp(int(std::lround((e0f[c] - float(p0)) * 0.5f)), 0, 127);
			q0[c] = uint8_t(q);
			ep0[c] = (q << 1) | p0;
		}
		for(int p1 = 0; p1 <= 1; p1++) {
			uint8_t q1[4];
			int ep1[4];
			for(int c = 0; c < 4; c++) {
				int q = std::clamp(int(std::lround((e1f[c] - float(p1)) * 0.5f)), 0, 127);
				q1[c] = uint8_t(q);
				ep1[c] = (q << 1) | p1;
			}

			int pal[16][4];
			for(int wIdx = 0; wIdx < 16; wIdx++) {
				int w = kBc7Weights4[wIdx];
				int iw = 64 - w;
				for(int c = 0; c < 4; c++) {
					pal[wIdx][c] = (iw * ep0[c] + w * ep1[c] + 32) >> 6;
				}
			}

			int dv[4] = { ep1[0] - ep0[0], ep1[1] - ep0[1], ep1[2] - ep0[2], ep1[3] - ep0[3] };
			int dLen2 = dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2] + dv[3] * dv[3];

			uint32_t totalErr = 0;
			uint8_t curIdx[16];
			for(int i = 0; i < 16; i++) {
				int guess = 0;
				if(dLen2 > 0) {
					int dotP = (int(block[i][0]) - ep0[0]) * dv[0]
					         + (int(block[i][1]) - ep0[1]) * dv[1]
					         + (int(block[i][2]) - ep0[2]) * dv[2]
					         + (int(block[i][3]) - ep0[3]) * dv[3];
					guess = std::clamp((dotP * 15 + dLen2 / 2) / dLen2, 0, 15);
				}
				int lo = std::max(0, guess - 1);
				int hi = std::min(15, guess + 1);
				int bestK = guess;
				int bErr = 1 << 30;
				for(int k = lo; k <= hi; k++) {
					int dr = int(block[i][0]) - pal[k][0];
					int dg = int(block[i][1]) - pal[k][1];
					int db = int(block[i][2]) - pal[k][2];
					int da = int(block[i][3]) - pal[k][3];
					int err = dr * dr + dg * dg + db * db + da * da;
					if(err < bErr) {
						bErr = err;
						bestK = k;
					}
				}
				curIdx[i] = uint8_t(bestK);
				totalErr += uint32_t(bErr);
			}

			if(totalErr < bestErr) {
				bestErr = totalErr;
				std::memcpy(bestQ0, q0, 4);
				std::memcpy(bestQ1, q1, 4);
				bestP0 = uint8_t(p0);
				bestP1 = uint8_t(p1);
				std::memcpy(bestIdx, curIdx, 16);
			}
		}
	}

	// Enforce BC7 anchor index 0 MSB == 0 (idx[0] <= 7) via lossless endpoint & weight symmetry
	if(bestIdx[0] >= 8u) {
		for(int c = 0; c < 4; c++) {
			std::swap(bestQ0[c], bestQ1[c]);
		}
		std::swap(bestP0, bestP1);
		for(int i = 0; i < 16; i++) {
			bestIdx[i] = uint8_t(15u - bestIdx[i]);
		}
	}

	BitWriter128 bw;
	bw.write(0x40u, 7); // Mode 6: 0b1000000 (6 zeros + 1)
	for(int c = 0; c < 4; c++) {
		bw.write(bestQ0[c], 7);
		bw.write(bestQ1[c], 7);
	}
	bw.write(bestP0, 1);
	bw.write(bestP1, 1);
	bw.write(bestIdx[0], 3);
	for(int i = 1; i < 16; i++) {
		bw.write(bestIdx[i], 4);
	}
	bw.store(out16);
}

void encodeBc7Mip(const RgbaImage & img, std::vector<uint8_t> & dst) {
	const uint32_t bw = std::max<uint32_t>(1u, (img.w + 3u) / 4u);
	const uint32_t bh = std::max<uint32_t>(1u, (img.h + 3u) / 4u);
	const size_t base = dst.size();
	dst.resize(base + size_t(bw) * size_t(bh) * 16u);

	uint8_t block[16][4];
	for(uint32_t by = 0; by < bh; by++) {
		for(uint32_t bx = 0; bx < bw; bx++) {
			fetchBlock4x4(img, bx, by, block);
			uint8_t * out = dst.data() + base + (size_t(by) * size_t(bw) + size_t(bx)) * 16u;
			encodeBc7Mode6Block(block, out);
		}
	}
}

void writeLe32(uint8_t * p, uint32_t v) {
	p[0] = uint8_t(v & 0xFFu);
	p[1] = uint8_t((v >> 8) & 0xFFu);
	p[2] = uint8_t((v >> 16) & 0xFFu);
	p[3] = uint8_t((v >> 24) & 0xFFu);
}

bool writeDx10DdsFile(const fs::path & dstPath, uint32_t w, uint32_t h, uint32_t mipCount,
                      uint32_t dxgiFmt, uint32_t blockBytes, uint32_t alphaMode,
                      const std::vector<uint8_t> & payload) {
	uint8_t hdr[148] = { };
	writeLe32(hdr + 0, 0x20534444u); // "DDS "
	writeLe32(hdr + 4, 124u);        // sizeof(DDS_HEADER)
	uint32_t flags = 0x1u | 0x2u | 0x4u | 0x1000u | 0x80000u; // CAPS|HEIGHT|WIDTH|PIXELFORMAT|LINEARSIZE
	if(mipCount > 1u) flags |= 0x20000u;                      // MIPMAPCOUNT
	writeLe32(hdr + 8, flags);
	writeLe32(hdr + 12, h);
	writeLe32(hdr + 16, w);
	const uint32_t pitchLinear = std::max<uint32_t>(1u, (w + 3u) / 4u) * std::max<uint32_t>(1u, (h + 3u) / 4u) * blockBytes;
	writeLe32(hdr + 20, pitchLinear);
	writeLe32(hdr + 28, mipCount);
	writeLe32(hdr + 76, 32u);         // sizeof(DDS_PIXELFORMAT)
	writeLe32(hdr + 80, 0x4u);        // DDPF_FOURCC
	writeLe32(hdr + 84, 0x30315844u); // "DX10"
	uint32_t caps = 0x1000u;          // DDSCAPS_TEXTURE
	if(mipCount > 1u) caps |= (0x8u | 0x400000u); // COMPLEX | MIPMAP
	writeLe32(hdr + 108, caps);
	// DDS_HEADER_DXT10 (offset 128..147)
	writeLe32(hdr + 128, dxgiFmt);
	writeLe32(hdr + 132, 3u); // D3D10_RESOURCE_DIMENSION_TEXTURE2D
	writeLe32(hdr + 136, 0u);
	writeLe32(hdr + 140, 1u); // arraySize = 1
	writeLe32(hdr + 144, alphaMode); // DDS_ALPHA_MODE_STRAIGHT (1) or DDS_ALPHA_MODE_OPAQUE (3)

	fs::path tmpPath = dstPath;
	tmpPath += ".tmp";
	std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
	if(!ofs.is_open()) {
		return false;
	}
	ofs.write(reinterpret_cast<const char *>(hdr), sizeof(hdr));
	ofs.write(reinterpret_cast<const char *>(payload.data()), std::streamsize(payload.size()));
	ofs.close();
	if(!ofs) {
		std::error_code ec;
		fs::remove(tmpPath, ec);
		return false;
	}
	std::error_code ec;
	fs::rename(tmpPath, dstPath, ec);
	return !ec;
}

MapKind classifyFile(const fs::path & p) {
	std::string name = p.filename().string();
	std::string full = p.generic_string();
	std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	std::transform(full.begin(), full.end(), full.begin(), [](unsigned char c) { return char(std::tolower(c)); });

	if(name.size() > 11 && name.substr(name.size() - 11) == "_normal.png") {
		return MapKind::Normal;
	}
	if(name.size() > 8 && name.substr(name.size() - 8) == "_orm.png") {
		return MapKind::Orm;
	}
	if(full.find("/interface/") != std::string::npos || name.find("[icon]") != std::string::npos) {
		return MapKind::Albedo2D;
	}
	return MapKind::Albedo3D;
}

bool processOnePng(const fs::path & pngPath, bool forceOverwrite, uint64_t & outDdsBytes, bool & outSkipped) {
	outDdsBytes = 0;
	outSkipped = false;

	std::string fullLower = pngPath.generic_string();
	std::transform(fullLower.begin(), fullLower.end(), fullLower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	// .cin illustrations are loaded once during non-interactive 2D cutscenes via CinematicTexture (.png)
	if(fullLower.find("/interface/illustrations/") != std::string::npos) {
		outSkipped = true;
		return true;
	}

	fs::path ddsPath = pngPath;
	ddsPath.replace_extension(".dds");
	if(!forceOverwrite && fs::exists(ddsPath)) {
		std::error_code ec1, ec2;
		auto tPng = fs::last_write_time(pngPath, ec1);
		auto tDds = fs::last_write_time(ddsPath, ec2);
		if(!ec1 && !ec2 && tDds >= tPng && fs::file_size(ddsPath, ec1) > 148) {
			outDdsBytes = fs::file_size(ddsPath, ec1);
			return true;
		}
	}

	std::ifstream ifs(pngPath, std::ios::binary | std::ios::ate);
	if(!ifs.is_open()) {
		return false;
	}
	const std::streamsize fileLen = ifs.tellg();
	if(fileLen <= 0 || fileLen > 256ll * 1024ll * 1024ll) {
		return false;
	}
	ifs.seekg(0, std::ios::beg);
	std::vector<uint8_t> rawBytes;
	rawBytes.resize(static_cast<size_t>(fileLen));
	if(!ifs.read(reinterpret_cast<char *>(rawBytes.data()), fileLen)) {
		return false;
	}
	ifs.close();

	int iw = 0, ih = 0, ic = 0;
	stbi::stbi_uc * decoded = stbi::stbi_load_from_memory(rawBytes.data(), int(rawBytes.size()), &iw, &ih, &ic, 4);
	rawBytes.clear();
	rawBytes.shrink_to_fit();
	if(!decoded || iw <= 0 || ih <= 0) {
		if(decoded) stbi::stbi_image_free(decoded);
		return false;
	}

	RgbaImage base;
	base.w = uint32_t(iw);
	base.h = uint32_t(ih);
	base.px.assign(decoded, decoded + size_t(iw) * size_t(ih) * 4u);
	stbi::stbi_image_free(decoded);

	bool allAlphaOpaque = (ic < 4);
	if(!allAlphaOpaque) {
		allAlphaOpaque = true;
		const size_t pxCount = size_t(base.w) * size_t(base.h);
		for(size_t p = 0; p < pxCount; p++) {
			if(base.px[p * 4u + 3u] < 255u) {
				allAlphaOpaque = false;
				break;
			}
		}
	}
	const uint32_t alphaMode = allAlphaOpaque ? 3u : 1u;

	const MapKind kind = classifyFile(pngPath);

	// Skip non-multiple-of-4 2D UI icons so they fall back to exact unpadded PNG dimensions
	if(kind == MapKind::Albedo2D && ((base.w % 4u) != 0u || (base.h % 4u) != 0u)) {
		outSkipped = true;
		return true;
	}

	uint32_t targetW = base.w;
	uint32_t targetH = base.h;
	if(kind == MapKind::Normal) {
		const uint32_t maxD = std::max(targetW, targetH);
		if(maxD > 1024u) {
			targetW = std::max<uint32_t>(4u, ((targetW * 1024u + maxD / 2u) / maxD) & ~3u);
			targetH = std::max<uint32_t>(4u, ((targetH * 1024u + maxD / 2u) / maxD) & ~3u);
		}
	} else if(kind == MapKind::Orm) {
		const uint32_t halfW = std::max<uint32_t>(std::min<uint32_t>(targetW, 128u), targetW / 2u);
		const uint32_t halfH = std::max<uint32_t>(std::min<uint32_t>(targetH, 128u), targetH / 2u);
		targetW = halfW;
		targetH = halfH;
		const uint32_t maxD = std::max(targetW, targetH);
		if(maxD > 512u) {
			targetW = std::max<uint32_t>(4u, ((targetW * 512u + maxD / 2u) / maxD) & ~3u);
			targetH = std::max<uint32_t>(4u, ((targetH * 512u + maxD / 2u) / maxD) & ~3u);
		}
	}
	if((targetW % 4u) != 0u || (targetH % 4u) != 0u) {
		if(targetW < 4u || targetH < 4u) {
			outSkipped = true;
			return true;
		}
		targetW &= ~3u;
		targetH &= ~3u;
	}

	RgbaImage cur = (targetW == base.w && targetH == base.h) ? std::move(base) : downsampleBox(base, targetW, targetH, kind);
	const uint32_t topW = cur.w;
	const uint32_t topH = cur.h;

	const bool buildMips = (kind != MapKind::Albedo2D);
	uint32_t mipCount = 0;
	std::vector<uint8_t> payload;

	uint32_t dxgiFmt = kDxgiBc7UnormSrgb;
	uint32_t blockBytes = 16u;
	if(kind == MapKind::Albedo2D) {
		dxgiFmt = kDxgiBc7Unorm;
		blockBytes = 16u;
	} else if(kind == MapKind::Normal) {
		dxgiFmt = kDxgiBc5Unorm;
		blockBytes = 16u;
	} else if(kind == MapKind::Orm) {
		dxgiFmt = kDxgiBc1Unorm;
		blockBytes = 8u;
	}

	payload.reserve(size_t((topW + 3u) / 4u) * size_t((topH + 3u) / 4u) * blockBytes * 2u);

	for(;;) {
		if(kind == MapKind::Normal) {
			encodeBc5Mip(cur, payload);
		} else if(kind == MapKind::Orm) {
			encodeBc1Mip(cur, payload);
		} else {
			encodeBc7Mip(cur, payload);
		}
		mipCount++;
		if(!buildMips || (cur.w == 1u && cur.h == 1u)) {
			break;
		}
		uint32_t nextW = std::max<uint32_t>(1u, cur.w >> 1u);
		uint32_t nextH = std::max<uint32_t>(1u, cur.h >> 1u);
		cur = downsampleBox(cur, nextW, nextH, kind);
	}

	if(!writeDx10DdsFile(ddsPath, topW, topH, mipCount, dxgiFmt, blockBytes, alphaMode, payload)) {
		return false;
	}
	outDdsBytes = 148ull + payload.size();
	return true;
}

bool stampExistingDdsAlphaMode(const fs::path & pngPath, bool & outOpaque, bool & outTouched) {
	outOpaque = false;
	outTouched = false;
	fs::path ddsPath = pngPath;
	ddsPath.replace_extension(".dds");
	std::error_code ec;
	if(!fs::exists(ddsPath, ec) || fs::file_size(ddsPath, ec) < 148) {
		return true;
	}
	// Fast-path check: PNG IHDR color_type (offset 25) == 0 or 2 has no alpha channel at all
	std::ifstream ifs(pngPath, std::ios::binary | std::ios::ate);
	if(!ifs.is_open()) {
		return false;
	}
	const std::streamsize fileLen = ifs.tellg();
	if(fileLen < 30 || fileLen > 256ll * 1024ll * 1024ll) {
		return false;
	}
	ifs.seekg(0, std::ios::beg);
	uint8_t pngHdr[30] = { };
	if(!ifs.read(reinterpret_cast<char *>(pngHdr), 30)) {
		return false;
	}
	static const uint8_t kPngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
	bool isOpaque = false;
	if(std::memcmp(pngHdr, kPngSig, 8) == 0 && (pngHdr[25] == 2u || pngHdr[25] == 0u)) {
		isOpaque = true;
	} else {
		ifs.seekg(0, std::ios::beg);
		std::vector<uint8_t> rawBytes;
		rawBytes.resize(static_cast<size_t>(fileLen));
		if(!ifs.read(reinterpret_cast<char *>(rawBytes.data()), fileLen)) {
			return false;
		}
		ifs.close();
		int iw = 0, ih = 0, ic = 0;
		stbi::stbi_uc * decoded = stbi::stbi_load_from_memory(rawBytes.data(), int(rawBytes.size()), &iw, &ih, &ic, 4);
		if(!decoded || iw <= 0 || ih <= 0) {
			if(decoded) stbi::stbi_image_free(decoded);
			return false;
		}
		isOpaque = (ic < 4);
		if(!isOpaque) {
			isOpaque = true;
			const size_t pxCount = size_t(iw) * size_t(ih);
			for(size_t p = 0; p < pxCount; p++) {
				if(decoded[p * 4u + 3u] < 255u) {
					isOpaque = false;
					break;
				}
			}
		}
		stbi::stbi_image_free(decoded);
	}
	outOpaque = isOpaque;
	const uint32_t wantedMode = isOpaque ? 3u : 1u;

	std::fstream fsDds(ddsPath, std::ios::in | std::ios::out | std::ios::binary);
	if(!fsDds.is_open()) {
		return false;
	}
	uint8_t hdr[148] = { };
	if(!fsDds.read(reinterpret_cast<char *>(hdr), 148)) {
		return false;
	}
	const uint32_t curMode = uint32_t(hdr[144]) | (uint32_t(hdr[145]) << 8)
	                       | (uint32_t(hdr[146]) << 16) | (uint32_t(hdr[147]) << 24);
	if(curMode == wantedMode) {
		return true;
	}
	uint8_t modeBytes[4];
	writeLe32(modeBytes, wantedMode);
	fsDds.seekp(144, std::ios::beg);
	fsDds.write(reinterpret_cast<const char *>(modeBytes), 4);
	fsDds.flush();
	outTouched = bool(fsDds);
	return bool(fsDds);
}

} // namespace

int main(int argc, char ** argv) {
	initSrgbLut();

	fs::path root = "mods/remaster/graph";
	int numThreads = 6;
	int limitFiles = 0;
	bool forceOverwrite = false;
	bool stampAlphaOnly = false;

	for(int i = 1; i < argc; i++) {
		std::string arg = argv[i];
		if(arg == "--force") {
			forceOverwrite = true;
		} else if(arg == "--stamp-alpha") {
			stampAlphaOnly = true;
		} else if(arg == "--threads" && i + 1 < argc) {
			numThreads = std::clamp(std::stoi(argv[++i]), 1, 16);
		} else if(arg == "--limit" && i + 1 < argc) {
			limitFiles = std::max(0, std::stoi(argv[++i]));
		} else {
			root = arg;
		}
	}

	if(!fs::exists(root)) {
		std::fprintf(stderr, "Directory not found: %s\n", root.string().c_str());
		return 1;
	}

	std::vector<fs::path> pngFiles;
	for(const auto & entry : fs::recursive_directory_iterator(root)) {
		if(!entry.is_regular_file()) continue;
		std::string ext = entry.path().extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
		if(ext == ".png") {
			pngFiles.push_back(entry.path());
		}
	}
	std::sort(pngFiles.begin(), pngFiles.end());
	if(limitFiles > 0 && int(pngFiles.size()) > limitFiles) {
		pngFiles.resize(size_t(limitFiles));
	}

	const size_t total = pngFiles.size();
	std::printf("[compress_dds] Found %zu PNG textures in %s (threads=%d)\n",
	            total, root.string().c_str(), numThreads);
	std::fflush(stdout);

	if(stampAlphaOnly) {
		std::atomic<size_t> idxAtom{ 0 };
		std::atomic<size_t> opaqueCnt{ 0 };
		std::atomic<size_t> alphaCnt{ 0 };
		std::atomic<size_t> touchedCnt{ 0 };
		std::atomic<size_t> errCnt{ 0 };
		auto t0 = std::chrono::steady_clock::now();
		std::vector<std::thread> pool;
		for(int t = 0; t < numThreads; t++) {
			pool.emplace_back([&]() {
				for(;;) {
					size_t idx = idxAtom.fetch_add(1, std::memory_order_relaxed);
					if(idx >= total) break;
					const MapKind kind = classifyFile(pngFiles[idx]);
					if(kind == MapKind::Normal || kind == MapKind::Orm) {
						continue;
					}
					bool isOp = false, touched = false;
					if(stampExistingDdsAlphaMode(pngFiles[idx], isOp, touched)) {
						if(isOp) opaqueCnt.fetch_add(1, std::memory_order_relaxed);
						else alphaCnt.fetch_add(1, std::memory_order_relaxed);
						if(touched) touchedCnt.fetch_add(1, std::memory_order_relaxed);
					} else {
						errCnt.fetch_add(1, std::memory_order_relaxed);
					}
				}
			});
		}
		for(auto & w : pool) w.join();
		double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("[compress_dds --stamp-alpha] DONE in %.2f s: opaque=%zu, alpha=%zu, updated=%zu, errors=%zu\n",
		            sec, opaqueCnt.load(), alphaCnt.load(), touchedCnt.load(), errCnt.load());
		return errCnt.load() == 0 ? 0 : 2;
	}

	auto tStart = std::chrono::steady_clock::now();
	std::atomic<size_t> nextIdx{ 0 };
	std::atomic<size_t> doneCount{ 0 };
	std::atomic<size_t> skipCount{ 0 };
	std::atomic<size_t> failCount{ 0 };
	std::atomic<uint64_t> totalDdsBytes{ 0 };

	std::vector<std::thread> workers;
	workers.reserve(size_t(numThreads));
	for(int t = 0; t < numThreads; t++) {
		workers.emplace_back([&]() {
			for(;;) {
				size_t idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
				if(idx >= total) break;
				uint64_t bytes = 0;
				bool skipped = false;
				if(processOnePng(pngFiles[idx], forceOverwrite, bytes, skipped)) {
					if(skipped) {
						skipCount.fetch_add(1, std::memory_order_relaxed);
					} else {
						totalDdsBytes.fetch_add(bytes, std::memory_order_relaxed);
					}
				} else {
					failCount.fetch_add(1, std::memory_order_relaxed);
					std::fprintf(stderr, "FAILED: %s\n", pngFiles[idx].string().c_str());
				}
				size_t d = doneCount.fetch_add(1, std::memory_order_relaxed) + 1;
				if((d % 500u) == 0u || d == total) {
					double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count();
					std::printf("[compress_dds] %zu / %zu (%.1f%%) | %.1f s | DDS=%.1f MB\n",
					            d, total, 100.0 * double(d) / double(std::max<size_t>(1, total)),
					            sec, double(totalDdsBytes.load()) / (1024.0 * 1024.0));
					std::fflush(stdout);
				}
			}
		});
	}
	for(auto & w : workers) {
		w.join();
	}

	double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count();
	std::printf("[compress_dds] DONE in %.2f s: encoded=%zu, skipped=%zu, failed=%zu, total DDS=%.1f MB\n",
	            elapsed, total - skipCount.load() - failCount.load(),
	            skipCount.load(), failCount.load(),
	            double(totalDdsBytes.load()) / (1024.0 * 1024.0));
	return failCount.load() == 0 ? 0 : 2;
}
