// Copyright 2026 Arx Reborn Contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Standalone utility to extract an Arx Fatalis .ftl file into centered JSON geometry
// (exact EERIE_OBJECT_CenterObjectCoordinates origin subtraction) for Blender 5.x remastering.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "graphics/data/FTLFormat.h"
#include "io/Blast.h"
#include "io/log/Logger.h"

bool Logger::isEnabled(const char *, LogLevel) { return false; }
void Logger::log(const char *, int, LogLevel, std::string_view) { }

static std::string escapeJson(const std::string & s) {
	std::string out;
	out.reserve(s.size() + 8);
	for(char c : s) {
		if(c == '\\') out += "\\\\";
		else if(c == '"') out += "\\\"";
		else if(static_cast<unsigned char>(c) >= 32) out.push_back(c);
	}
	return out;
}

int main(int argc, char ** argv) {
	if(argc < 3) {
		std::fprintf(stderr, "Usage: ftl_to_json <input.ftl> <output.json>\n");
		return 1;
	}
	std::ifstream ifs(argv[1], std::ios::binary);
	if(!ifs) {
		std::fprintf(stderr, "Cannot open %s\n", argv[1]);
		return 2;
	}
	std::string buf((std::istreambuf_iterator<char>(ifs)), {});
	if(buf.size() >= 3 && (buf[0] != 'F' || buf[1] != 'T' || buf[2] != 'L')) {
		buf = blast(buf);
	}
	if(buf.size() < sizeof(ARX_FTL_PRIMARY_HEADER) + 512 + sizeof(ARX_FTL_SECONDARY_HEADER)) {
		std::fprintf(stderr, "Invalid FTL %s\n", argv[1]);
		return 3;
	}
	size_t pos = sizeof(ARX_FTL_PRIMARY_HEADER) + 512;
	const auto * sh = reinterpret_cast<const ARX_FTL_SECONDARY_HEADER *>(buf.data() + pos);
	if(sh->offset_3Ddata < 0 || size_t(sh->offset_3Ddata) >= buf.size()) {
		return 4;
	}
	pos = size_t(sh->offset_3Ddata);
	const auto * h3 = reinterpret_cast<const ARX_FTL_3D_DATA_HEADER *>(buf.data() + pos);
	pos += sizeof(ARX_FTL_3D_DATA_HEADER);

	if(h3->nb_vertex <= 0 || h3->nb_faces <= 0 || h3->origin < 0 || h3->origin >= h3->nb_vertex) {
		return 5;
	}
	std::vector<EERIE_OLD_VERTEX> verts(size_t(h3->nb_vertex));
	for(int i = 0; i < h3->nb_vertex; i++) {
		std::memcpy(&verts[size_t(i)], buf.data() + pos, sizeof(EERIE_OLD_VERTEX));
		pos += sizeof(EERIE_OLD_VERTEX);
	}
	const SavedVec3 orig = verts[size_t(h3->origin)].v;

	std::vector<EERIE_FACE_FTL> faces(size_t(h3->nb_faces));
	for(int i = 0; i < h3->nb_faces; i++) {
		std::memcpy(&faces[size_t(i)], buf.data() + pos, sizeof(EERIE_FACE_FTL));
		pos += sizeof(EERIE_FACE_FTL);
	}

	std::vector<std::string> mats(size_t(h3->nb_maps));
	for(int i = 0; i < h3->nb_maps; i++) {
		Texture_Container_FTL tc;
		std::memcpy(&tc, buf.data() + pos, sizeof(Texture_Container_FTL));
		pos += sizeof(Texture_Container_FTL);
		mats[size_t(i)] = std::string(tc.name, strnlen(tc.name, sizeof(tc.name)));
	}

	std::ofstream ofs(argv[2], std::ios::trunc);
	if(!ofs) {
		return 6;
	}
	ofs << "{\n";
	ofs << "  \"nb_groups\": " << h3->nb_groups << ",\n";
	ofs << "  \"origin\": " << h3->origin << ",\n";
	ofs << "  \"materials\": [";
	for(size_t i = 0; i < mats.size(); i++) {
		if(i) ofs << ", ";
		ofs << "\"" << escapeJson(mats[i]) << "\"";
	}
	ofs << "],\n";
	ofs << "  \"vertices\": [\n";
	for(size_t i = 0; i < verts.size(); i++) {
		// Exact EERIE_OBJECT_CenterObjectCoordinates subtraction
		float x = verts[i].v.x - orig.x;
		float y = verts[i].v.y - orig.y;
		float z = verts[i].v.z - orig.z;
		if(i) ofs << ",\n";
		ofs << "    [" << x << ", " << y << ", " << z << "]";
	}
	ofs << "\n  ],\n";
	ofs << "  \"faces\": [\n";
	for(size_t i = 0; i < faces.size(); i++) {
		const auto & f = faces[i];
		if(i) ofs << ",\n";
		ofs << "    {\"v\": [" << f.vid[0] << ", " << f.vid[1] << ", " << f.vid[2] << "], "
		    << "\"u\": [" << f.u[0] << ", " << f.u[1] << ", " << f.u[2] << "], "
		    << "\"w\": [" << f.v[0] << ", " << f.v[1] << ", " << f.v[2] << "], "
		    << "\"mat\": " << f.texid << ", "
		    << "\"type\": " << f.facetype << ", "
		    << "\"trans\": " << f.transval << "}";
	}
	ofs << "\n  ]\n";
	ofs << "}\n";
	return 0;
}
