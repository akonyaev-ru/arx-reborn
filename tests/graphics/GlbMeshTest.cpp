/*
 * Copyright 2026 Arx Reborn Contributors
 *
 * This file is part of Arx Reborn (fork of Arx Libertatis).
 *
 * Arx Reborn is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include "graphics/GlbMeshTest.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "graphics/data/GlbMesh.h"

CPPUNIT_TEST_SUITE_REGISTRATION(GlbMeshTest);

namespace {

void appendLe32(std::vector<u8> & dst, u32 v) {
	dst.push_back(u8(v & 0xFFu));
	dst.push_back(u8((v >> 8) & 0xFFu));
	dst.push_back(u8((v >> 16) & 0xFFu));
	dst.push_back(u8((v >> 24) & 0xFFu));
}

void appendLe16(std::vector<u8> & dst, u16 v) {
	dst.push_back(u8(v & 0xFFu));
	dst.push_back(u8((v >> 8) & 0xFFu));
}

void appendF32(std::vector<u8> & dst, float f) {
	u32 bits = 0;
	std::memcpy(&bits, &f, sizeof(float));
	appendLe32(dst, bits);
}

std::vector<u8> buildMinimalGlb(const std::string & matName, bool doubleSided) {
	std::vector<u8> bin;
	// 3 positions in glTF (+Y up): (0,0,0), (2,0,0), (0,4,1)
	const float pos[9] = { 0.f, 0.f, 0.f, 2.f, 0.f, 0.f, 0.f, 4.f, 1.f };
	for(float f : pos) appendF32(bin, f);
	// 3 normals: (0,0,1)
	const float nrm[9] = { 0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f };
	for(float f : nrm) appendF32(bin, f);
	// 3 UVs
	const float uv[6] = { 0.f, 0.f, 1.f, 0.f, 0.f, 1.f };
	for(float f : uv) appendF32(bin, f);
	// 3 u16 indices
	appendLe16(bin, 0);
	appendLe16(bin, 1);
	appendLe16(bin, 2);
	while((bin.size() & 3u) != 0u) bin.push_back(0);
	
	std::string json =
		"{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
		"\"nodes\":[{\"mesh\":0}],"
		"\"materials\":[{\"name\":\"" + matName + "\",\"doubleSided\":" + (doubleSided ? "true" : "false") + "}],"
		"\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
		"\"bufferViews\":["
		"{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
		"{\"buffer\":0,\"byteOffset\":36,\"byteLength\":36},"
		"{\"buffer\":0,\"byteOffset\":72,\"byteLength\":24},"
		"{\"buffer\":0,\"byteOffset\":96,\"byteLength\":6}],"
		"\"accessors\":["
		"{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
		"{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
		"{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
		"{\"bufferView\":3,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}]}";
	while((json.size() & 3u) != 0u) json.push_back(' ');
	
	const u32 totalLen = u32(12 + 8 + json.size() + 8 + bin.size());
	std::vector<u8> glb;
	appendLe32(glb, 0x46546C67u);
	appendLe32(glb, 2u);
	appendLe32(glb, totalLen);
	appendLe32(glb, u32(json.size()));
	appendLe32(glb, 0x4E4F534Au);
	glb.insert(glb.end(), json.begin(), json.end());
	appendLe32(glb, u32(bin.size()));
	appendLe32(glb, 0x004E4942u);
	glb.insert(glb.end(), bin.begin(), bin.end());
	return glb;
}

} // namespace

void GlbMeshTest::parseValidTriangleAndCoordinateRotationTest() {
	std::vector<u8> glb = buildMinimalGlb("arx_mat_0", false);
	std::vector<GlbMaterialSlotHint> hints = { { "longsword", PolyType(0), 0.f } };
	auto mesh = loadGlbMeshFromMemory(glb.data(), glb.size(), "test/sword.glb", hints);
	CPPUNIT_ASSERT(mesh != nullptr);
	CPPUNIT_ASSERT_EQUAL(size_t(3), mesh->vertices.size());
	CPPUNIT_ASSERT_EQUAL(size_t(3), mesh->indices.size());
	CPPUNIT_ASSERT_EQUAL(size_t(1), mesh->submeshes.size());
	
	// R_x(180 deg): (0, 4, 1) -> (0, -4, -1), normal (0, 0, 1) -> (0, 0, -1)
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, mesh->vertices[2].pos.x, 1e-5);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(-4.0, mesh->vertices[2].pos.y, 1e-5);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(-1.0, mesh->vertices[2].pos.z, 1e-5);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(-1.0, mesh->vertices[0].norm.z, 1e-5);
	
	// Verify det = +1 preserves winding orientation relative to rotated normal
	Vec3f e1 = mesh->vertices[1].pos - mesh->vertices[0].pos;
	Vec3f e2 = mesh->vertices[2].pos - mesh->vertices[0].pos;
	Vec3f geomNorm = glm::cross(e1, e2);
	CPPUNIT_ASSERT(glm::dot(geomNorm, mesh->vertices[0].norm) > 0.f);
}

void GlbMeshTest::materialMappingAndFlagInheritanceTest() {
	std::vector<u8> glb = buildMinimalGlb("arx_mat_1_trans_tv65", true);
	std::vector<GlbMaterialSlotHint> hints = {
		{ "base", PolyType(0), 0.f },
		{ "glass", PolyType(0), 0.f }
	};
	auto mesh = loadGlbMeshFromMemory(glb.data(), glb.size(), "test/potion.glb", hints);
	CPPUNIT_ASSERT(mesh != nullptr);
	CPPUNIT_ASSERT_EQUAL(size_t(1), mesh->submeshes.size());
	CPPUNIT_ASSERT_EQUAL(size_t(1), size_t(mesh->submeshes[0].materialIndex));
	CPPUNIT_ASSERT(mesh->submeshes[0].doubleSided);
	CPPUNIT_ASSERT((mesh->submeshes[0].extraFlags & POLY_TRANS) != 0);
	CPPUNIT_ASSERT_DOUBLES_EQUAL(0.65, mesh->submeshes[0].transval, 1e-4);
}

void GlbMeshTest::rejectCorruptOrTruncatedGlbTest() {
	std::vector<u8> glb = buildMinimalGlb("arx_mat_0", false);
	std::vector<GlbMaterialSlotHint> hints = { { "base", PolyType(0), 0.f } };
	// Truncated buffer must return nullptr safely without OOB reads
	CPPUNIT_ASSERT(loadGlbMeshFromMemory(glb.data(), glb.size() / 2, "test/bad.glb", hints) == nullptr);
	// Wrong magic
	glb[0] = 'X';
	CPPUNIT_ASSERT(loadGlbMeshFromMemory(glb.data(), glb.size(), "test/badmagic.glb", hints) == nullptr);
}
