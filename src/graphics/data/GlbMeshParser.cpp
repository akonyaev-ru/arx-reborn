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
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace arx_glb_parser {

std::atomic<u64> g_nextGpuMeshId{ 1 };

u32 readLe32(const u8 * p) {
	return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24);
}

u16 readLe16(const u8 * p) {
	return u16(u32(p[0]) | (u32(p[1]) << 8));
}

float readLeF32(const u8 * p) {
	u32 bits = readLe32(p);
	float v = 0.f;
	std::memcpy(&v, &bits, sizeof(float));
	return v;
}

std::string toLowerAscii(std::string_view sv) {
	std::string out(sv);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
		return char(std::tolower(c));
	});
	return out;
}

struct JsonValue {
	enum Type : u8 {
		Null,
		Bool,
		Number,
		String,
		Array,
		Object
	};
	Type type = Null;
	bool boolVal = false;
	double numVal = 0.0;
	std::string strVal;
	std::vector<JsonValue> arrVal;
	std::map<std::string, JsonValue> objVal;
	
	const JsonValue * get(const std::string & key) const {
		if(type != Object) {
			return nullptr;
		}
		auto it = objVal.find(key);
		return (it != objVal.end()) ? &it->second : nullptr;
	}
	
	bool asInt(int & out) const {
		if(type != Number || !std::isfinite(numVal)) {
			return false;
		}
		out = int(std::llround(numVal));
		return true;
	}
	
	bool asSize(size_t & out) const {
		if(type != Number || !std::isfinite(numVal) || numVal < 0.0) {
			return false;
		}
		out = size_t(std::llround(numVal));
		return true;
	}
	
	float asFloat(float fallback = 0.f) const {
		return (type == Number && std::isfinite(numVal)) ? float(numVal) : fallback;
	}
};

class JsonParser {
	
	const char * m_data;
	size_t m_size;
	size_t m_pos = 0;
	int m_depth = 0;
	
	void skipWs() {
		while(m_pos < m_size) {
			unsigned char c = static_cast<unsigned char>(m_data[m_pos]);
			if(c == ' ' || c == '\t' || c == '\r' || c == '\n') {
				m_pos++;
			} else {
				break;
			}
		}
	}
	
	bool parseString(std::string & out) {
		if(m_pos >= m_size || m_data[m_pos] != '"') {
			return false;
		}
		m_pos++;
		out.clear();
		while(m_pos < m_size) {
			char c = m_data[m_pos++];
			if(c == '"') {
				return true;
			}
			if(c == '\\') {
				if(m_pos >= m_size) {
					return false;
				}
				char esc = m_data[m_pos++];
				switch(esc) {
					case '"':  out.push_back('"'); break;
					case '\\': out.push_back('\\'); break;
					case '/':  out.push_back('/'); break;
					case 'b':  out.push_back('\b'); break;
					case 'f':  out.push_back('\f'); break;
					case 'n':  out.push_back('\n'); break;
					case 'r':  out.push_back('\r'); break;
					case 't':  out.push_back('\t'); break;
					case 'u': {
						if(m_pos + 4 > m_size) {
							return false;
						}
						unsigned int cp = 0;
						for(int i = 0; i < 4; i++) {
							char h = m_data[m_pos++];
							cp <<= 4;
							if(h >= '0' && h <= '9') cp |= unsigned(h - '0');
							else if(h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
							else if(h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
							else return false;
						}
						if(cp < 0x80u) {
							out.push_back(char(cp));
						} else if(cp < 0x800u) {
							out.push_back(char(0xC0u | (cp >> 6)));
							out.push_back(char(0x80u | (cp & 0x3Fu)));
						} else {
							out.push_back(char(0xE0u | (cp >> 12)));
							out.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
							out.push_back(char(0x80u | (cp & 0x3Fu)));
						}
						break;
					}
					default:
						return false;
				}
			} else {
				out.push_back(c);
			}
		}
		return false;
	}
	
	bool parseNumber(double & out) {
		size_t start = m_pos;
		if(m_pos < m_size && m_data[m_pos] == '-') m_pos++;
		bool anyDigit = false;
		while(m_pos < m_size && std::isdigit(static_cast<unsigned char>(m_data[m_pos]))) {
			m_pos++;
			anyDigit = true;
		}
		if(!anyDigit) {
			return false;
		}
		if(m_pos < m_size && m_data[m_pos] == '.') {
			m_pos++;
			while(m_pos < m_size && std::isdigit(static_cast<unsigned char>(m_data[m_pos]))) {
				m_pos++;
			}
		}
		if(m_pos < m_size && (m_data[m_pos] == 'e' || m_data[m_pos] == 'E')) {
			m_pos++;
			if(m_pos < m_size && (m_data[m_pos] == '+' || m_data[m_pos] == '-')) m_pos++;
			while(m_pos < m_size && std::isdigit(static_cast<unsigned char>(m_data[m_pos]))) {
				m_pos++;
			}
		}
		std::string token(m_data + start, m_pos - start);
		char * endPtr = nullptr;
		out = std::strtod(token.c_str(), &endPtr);
		return endPtr && endPtr == token.c_str() + token.size();
	}
	
public:
	
	JsonParser(const char * data, size_t size) : m_data(data), m_size(size) { }
	
	bool parseValue(JsonValue & out) {
		if(m_depth > 64) {
			return false;
		}
		skipWs();
		if(m_pos >= m_size) {
			return false;
		}
		char c = m_data[m_pos];
		if(c == '{') {
			m_pos++;
			m_depth++;
			out = JsonValue();
			out.type = JsonValue::Object;
			skipWs();
			if(m_pos < m_size && m_data[m_pos] == '}') {
				m_pos++;
				m_depth--;
				return true;
			}
			for(;;) {
				skipWs();
				std::string key;
				if(!parseString(key)) {
					m_depth--;
					return false;
				}
				skipWs();
				if(m_pos >= m_size || m_data[m_pos] != ':') {
					m_depth--;
					return false;
				}
				m_pos++;
				JsonValue val;
				if(!parseValue(val)) {
					m_depth--;
					return false;
				}
				out.objVal.emplace(std::move(key), std::move(val));
				skipWs();
				if(m_pos >= m_size) {
					m_depth--;
					return false;
				}
				if(m_data[m_pos] == '}') {
					m_pos++;
					m_depth--;
					return true;
				}
				if(m_data[m_pos] != ',') {
					m_depth--;
					return false;
				}
				m_pos++;
			}
		} else if(c == '[') {
			m_pos++;
			m_depth++;
			out = JsonValue();
			out.type = JsonValue::Array;
			skipWs();
			if(m_pos < m_size && m_data[m_pos] == ']') {
				m_pos++;
				m_depth--;
				return true;
			}
			for(;;) {
				JsonValue elem;
				if(!parseValue(elem)) {
					m_depth--;
					return false;
				}
				out.arrVal.push_back(std::move(elem));
				skipWs();
				if(m_pos >= m_size) {
					m_depth--;
					return false;
				}
				if(m_data[m_pos] == ']') {
					m_pos++;
					m_depth--;
					return true;
				}
				if(m_data[m_pos] != ',') {
					m_depth--;
					return false;
				}
				m_pos++;
			}
		} else if(c == '"') {
			out = JsonValue();
			out.type = JsonValue::String;
			return parseString(out.strVal);
		} else if(c == 't' && m_pos + 4 <= m_size && std::memcmp(m_data + m_pos, "true", 4) == 0) {
			m_pos += 4;
			out = JsonValue();
			out.type = JsonValue::Bool;
			out.boolVal = true;
			return true;
		} else if(c == 'f' && m_pos + 5 <= m_size && std::memcmp(m_data + m_pos, "false", 5) == 0) {
			m_pos += 5;
			out = JsonValue();
			out.type = JsonValue::Bool;
			out.boolVal = false;
			return true;
		} else if(c == 'n' && m_pos + 4 <= m_size && std::memcmp(m_data + m_pos, "null", 4) == 0) {
			m_pos += 4;
			out = JsonValue();
			out.type = JsonValue::Null;
			return true;
		} else if(c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
			out = JsonValue();
			out.type = JsonValue::Number;
			return parseNumber(out.numVal);
		}
		return false;
	}
	
};

struct AccessorView {
	const u8 * base = nullptr;
	size_t count = 0;
	size_t stride = 0;
	int componentType = 0;
	int numComponents = 0;
};

int numComponentsForType(const std::string & t) {
	if(t == "SCALAR") return 1;
	if(t == "VEC2") return 2;
	if(t == "VEC3") return 3;
	if(t == "VEC4") return 4;
	return 0;
}

size_t componentByteSize(int compType) {
	switch(compType) {
		case 5120:
		case 5121:
			return 1;
		case 5122:
		case 5123:
			return 2;
		case 5125:
		case 5126:
			return 4;
		default:
			return 0;
	}
}

bool resolveAccessor(const JsonValue & root, size_t accessorIdx,
                     const u8 * binData, size_t binSize, AccessorView & out) {
	const JsonValue * accessors = root.get("accessors");
	const JsonValue * bufferViews = root.get("bufferViews");
	if(!accessors || accessors->type != JsonValue::Array || accessorIdx >= accessors->arrVal.size()
	   || !bufferViews || bufferViews->type != JsonValue::Array) {
		return false;
	}
	const JsonValue & acc = accessors->arrVal[accessorIdx];
	size_t bvIdx = 0;
	size_t count = 0;
	int compType = 0;
	if(const JsonValue * v = acc.get("bufferView"); !v || !v->asSize(bvIdx) || bvIdx >= bufferViews->arrVal.size()) {
		return false;
	}
	if(const JsonValue * v = acc.get("count"); !v || !v->asSize(count) || count == 0) {
		return false;
	}
	if(const JsonValue * v = acc.get("componentType"); !v || !v->asInt(compType)) {
		return false;
	}
	const JsonValue * typeVal = acc.get("type");
	if(!typeVal || typeVal->type != JsonValue::String) {
		return false;
	}
	int numComp = numComponentsForType(typeVal->strVal);
	size_t compBytes = componentByteSize(compType);
	if(numComp <= 0 || compBytes == 0) {
		return false;
	}
	size_t accOffset = 0;
	if(const JsonValue * v = acc.get("byteOffset")) {
		if(!v->asSize(accOffset)) {
			return false;
		}
	}
	
	const JsonValue & bv = bufferViews->arrVal[bvIdx];
	size_t bvOffset = 0;
	size_t bvLength = 0;
	size_t bvStride = 0;
	if(const JsonValue * v = bv.get("byteOffset")) {
		if(!v->asSize(bvOffset)) {
			return false;
		}
	}
	if(const JsonValue * v = bv.get("byteLength"); !v || !v->asSize(bvLength)) {
		return false;
	}
	if(const JsonValue * v = bv.get("byteStride")) {
		if(!v->asSize(bvStride)) {
			return false;
		}
	}
	
	const size_t elemBytes = size_t(numComp) * compBytes;
	const size_t stride = (bvStride >= elemBytes) ? bvStride : elemBytes;
	const size_t totalOffset = bvOffset + accOffset;
	const size_t requiredSpan = (count - 1) * stride + elemBytes;
	if(bvOffset > binSize || bvLength > binSize - bvOffset) {
		return false;
	}
	if(accOffset > bvLength || requiredSpan > bvLength - accOffset) {
		return false;
	}
	
	out.base = binData + totalOffset;
	out.count = count;
	out.stride = stride;
	out.componentType = compType;
	out.numComponents = numComp;
	return true;
}

glm::mat4 parseNodeMatrix(const JsonValue & node) {
	if(const JsonValue * matVal = node.get("matrix"); matVal && matVal->type == JsonValue::Array && matVal->arrVal.size() == 16) {
		glm::mat4 m(1.f);
		for(int c = 0; c < 4; c++) {
			for(int r = 0; r < 4; r++) {
				m[c][r] = matVal->arrVal[size_t(c * 4 + r)].asFloat(c == r ? 1.f : 0.f);
			}
		}
		return m;
	}
	glm::vec3 tr(0.f);
	if(const JsonValue * tVal = node.get("translation"); tVal && tVal->type == JsonValue::Array && tVal->arrVal.size() == 3) {
		tr = glm::vec3(tVal->arrVal[0].asFloat(), tVal->arrVal[1].asFloat(), tVal->arrVal[2].asFloat());
	}
	glm::quat rot(1.f, 0.f, 0.f, 0.f);
	if(const JsonValue * rVal = node.get("rotation"); rVal && rVal->type == JsonValue::Array && rVal->arrVal.size() == 4) {
		rot = glm::quat(rVal->arrVal[3].asFloat(1.f), rVal->arrVal[0].asFloat(),
		                rVal->arrVal[1].asFloat(), rVal->arrVal[2].asFloat());
	}
	glm::vec3 sc(1.f);
	if(const JsonValue * sVal = node.get("scale"); sVal && sVal->type == JsonValue::Array && sVal->arrVal.size() == 3) {
		sc = glm::vec3(sVal->arrVal[0].asFloat(1.f), sVal->arrVal[1].asFloat(1.f), sVal->arrVal[2].asFloat(1.f));
	}
	return glm::translate(glm::mat4(1.f), tr) * glm::mat4_cast(rot) * glm::scale(glm::mat4(1.f), sc);
}

void resolveMaterialMapping(const JsonValue * materialsArr, int gltfMatIdx,
                            const std::vector<GlbMaterialSlotHint> & hints,
                            GpuSubMesh & outSub) {
	outSub.materialIndex = hints.empty() ? MaterialId() : MaterialId(0);
	outSub.extraFlags = 0;
	outSub.transval = 0.f;
	outSub.doubleSided = false;
	
	std::string matName;
	bool gltfDoubleSided = false;
	bool gltfBlend = false;
	if(materialsArr && materialsArr->type == JsonValue::Array
	   && gltfMatIdx >= 0 && size_t(gltfMatIdx) < materialsArr->arrVal.size()) {
		const JsonValue & m = materialsArr->arrVal[size_t(gltfMatIdx)];
		if(const JsonValue * n = m.get("name"); n && n->type == JsonValue::String) {
			matName = toLowerAscii(n->strVal);
		}
		if(const JsonValue * ds = m.get("doubleSided"); ds && ds->type == JsonValue::Bool) {
			gltfDoubleSided = ds->boolVal;
		}
		if(const JsonValue * am = m.get("alphaMode"); am && am->type == JsonValue::String && am->strVal == "BLEND") {
			gltfBlend = true;
		}
	}
	
	bool matchedSlot = false;
	if(!matName.empty() && !hints.empty()) {
		const size_t pos = matName.find("arx_mat_");
		if(pos != std::string::npos) {
			const char * numStart = matName.c_str() + pos + 8;
			char * numEnd = nullptr;
			long idx = std::strtol(numStart, &numEnd, 10);
			if(numEnd > numStart && idx >= 0 && size_t(idx) < hints.size()) {
				outSub.materialIndex = MaterialId(idx);
				matchedSlot = true;
			}
		}
		if(!matchedSlot) {
			for(size_t i = 0; i < hints.size(); i++) {
				if(!hints[i].textureStem.empty() && matName.find(hints[i].textureStem) != std::string::npos) {
					outSub.materialIndex = MaterialId(i);
					matchedSlot = true;
					break;
				}
			}
		}
	}
	
	if(outSub.materialIndex && size_t(outSub.materialIndex) < hints.size()) {
		const GlbMaterialSlotHint & h = hints[size_t(outSub.materialIndex)];
		outSub.extraFlags = h.inheritedFlags;
		outSub.transval = h.inheritedTransval;
		if(h.inheritedFlags & POLY_DOUBLESIDED) {
			outSub.doubleSided = true;
		}
	}
	
	if(gltfDoubleSided || matName.find("_dbl") != std::string::npos) {
		outSub.doubleSided = true;
		outSub.extraFlags |= POLY_DOUBLESIDED;
	}
	if(matName.find("_glow") != std::string::npos) {
		outSub.extraFlags |= POLY_GLOW;
	}
	if(gltfBlend || matName.find("_trans") != std::string::npos) {
		outSub.extraFlags |= POLY_TRANS;
		if(outSub.transval <= 0.f) {
			outSub.transval = 0.5f;
		}
	}
	if(const size_t tvPos = matName.find("_tv"); tvPos != std::string::npos) {
		const char * s = matName.c_str() + tvPos + 3;
		char * e = nullptr;
		long pct = std::strtol(s, &e, 10);
		if(e > s && pct >= 0 && pct <= 400) {
			outSub.extraFlags |= POLY_TRANS;
			outSub.transval = float(pct) * 0.01f;
		}
	}
}

void appendMeshNode(const JsonValue & root, size_t meshIdx, const glm::mat4 & nodeMat,
                    const u8 * binData, size_t binSize,
                    const std::vector<GlbMaterialSlotHint> & hints,
                    GpuMeshOverride & outMesh) {
	const JsonValue * meshes = root.get("meshes");
	if(!meshes || meshes->type != JsonValue::Array || meshIdx >= meshes->arrVal.size()) {
		return;
	}
	const JsonValue * primitives = meshes->arrVal[meshIdx].get("primitives");
	if(!primitives || primitives->type != JsonValue::Array) {
		return;
	}
	const JsonValue * materialsArr = root.get("materials");
	
	const glm::mat3 normMat = glm::mat3(glm::transpose(glm::inverse(nodeMat)));
	const bool flipWinding = (glm::determinant(glm::mat3(nodeMat)) < 0.f);
	
	for(const JsonValue & prim : primitives->arrVal) {
		int mode = 4;
		if(const JsonValue * mv = prim.get("mode")) {
			mv->asInt(mode);
		}
		if(mode != 4) {
			continue;
		}
		const JsonValue * attrs = prim.get("attributes");
		if(!attrs || attrs->type != JsonValue::Object) {
			continue;
		}
		size_t posAccIdx = 0;
		if(const JsonValue * pv = attrs->get("POSITION"); !pv || !pv->asSize(posAccIdx)) {
			continue;
		}
		AccessorView posView;
		if(!resolveAccessor(root, posAccIdx, binData, binSize, posView)
		   || posView.componentType != 5126 || posView.numComponents != 3) {
			continue;
		}
		
		AccessorView normView;
		bool hasNorm = false;
		if(const JsonValue * nv = attrs->get("NORMAL")) {
			size_t normAccIdx = 0;
			if(nv->asSize(normAccIdx) && resolveAccessor(root, normAccIdx, binData, binSize, normView)
			   && normView.componentType == 5126 && normView.numComponents == 3 && normView.count == posView.count) {
				hasNorm = true;
			}
		}
		
		AccessorView uvView;
		bool hasUv = false;
		if(const JsonValue * uv = attrs->get("TEXCOORD_0")) {
			size_t uvAccIdx = 0;
			if(uv->asSize(uvAccIdx) && resolveAccessor(root, uvAccIdx, binData, binSize, uvView)
			   && uvView.componentType == 5126 && uvView.numComponents == 2 && uvView.count == posView.count) {
				hasUv = true;
			}
		}
		
		const u32 baseVertex = u32(outMesh.vertices.size());
		const u32 firstIndex = u32(outMesh.indices.size());
		
		outMesh.vertices.reserve(outMesh.vertices.size() + posView.count);
		for(size_t i = 0; i < posView.count; i++) {
			const u8 * pp = posView.base + i * posView.stride;
			glm::vec4 pGltf = nodeMat * glm::vec4(readLeF32(pp + 0), readLeF32(pp + 4), readLeF32(pp + 8), 1.f);
			Vec3f pArx(pGltf.x, -pGltf.y, -pGltf.z);
			
			Vec3f nArx(0.f, -1.f, 0.f);
			if(hasNorm) {
				const u8 * np = normView.base + i * normView.stride;
				glm::vec3 nGltf = normMat * glm::vec3(readLeF32(np + 0), readLeF32(np + 4), readLeF32(np + 8));
				float len = glm::length(nGltf);
				if(len > 1e-6f) {
					nGltf /= len;
					nArx = Vec3f(nGltf.x, -nGltf.y, -nGltf.z);
				}
			}
			
			Vec2f uvCoord(0.f);
			if(hasUv) {
				const u8 * up = uvView.base + i * uvView.stride;
				uvCoord = Vec2f(readLeF32(up + 0), readLeF32(up + 4));
			}
			
			outMesh.vertices.push_back({ pArx, nArx, uvCoord });
		}
		
		if(const JsonValue * iv = prim.get("indices")) {
			size_t idxAccIdx = 0;
			AccessorView idxView;
			if(!iv->asSize(idxAccIdx) || !resolveAccessor(root, idxAccIdx, binData, binSize, idxView)
			   || idxView.numComponents != 1) {
				outMesh.vertices.resize(baseVertex);
				continue;
			}
			outMesh.indices.reserve(outMesh.indices.size() + idxView.count);
			for(size_t i = 0; i < idxView.count; i++) {
				const u8 * ip = idxView.base + i * idxView.stride;
				u32 idxVal = 0;
				if(idxView.componentType == 5123) {
					idxVal = u32(readLe16(ip));
				} else if(idxView.componentType == 5125) {
					idxVal = readLe32(ip);
				} else if(idxView.componentType == 5121) {
					idxVal = u32(ip[0]);
				} else {
					outMesh.vertices.resize(baseVertex);
					outMesh.indices.resize(firstIndex);
					break;
				}
				if(idxVal >= posView.count) {
					idxVal = 0;
				}
				outMesh.indices.push_back(baseVertex + idxVal);
			}
		} else {
			outMesh.indices.reserve(outMesh.indices.size() + posView.count);
			for(size_t i = 0; i < posView.count; i++) {
				outMesh.indices.push_back(baseVertex + u32(i));
			}
		}
		
		const u32 indexCount = u32(outMesh.indices.size()) - firstIndex;
		if(indexCount < 3 || (indexCount % 3) != 0) {
			outMesh.vertices.resize(baseVertex);
			outMesh.indices.resize(firstIndex);
			continue;
		}
		
		if(flipWinding) {
			for(u32 i = firstIndex; i + 2 < firstIndex + indexCount; i += 3) {
				std::swap(outMesh.indices[i + 1], outMesh.indices[i + 2]);
			}
		}
		
		if(!hasNorm) {
			for(size_t i = baseVertex; i < outMesh.vertices.size(); i++) {
				outMesh.vertices[i].norm = Vec3f(0.f);
			}
			for(u32 i = firstIndex; i + 2 < firstIndex + indexCount; i += 3) {
				const u32 i0 = outMesh.indices[i + 0];
				const u32 i1 = outMesh.indices[i + 1];
				const u32 i2 = outMesh.indices[i + 2];
				Vec3f e1 = outMesh.vertices[i1].pos - outMesh.vertices[i0].pos;
				Vec3f e2 = outMesh.vertices[i2].pos - outMesh.vertices[i0].pos;
				Vec3f fn = glm::cross(e1, e2);
				outMesh.vertices[i0].norm += fn;
				outMesh.vertices[i1].norm += fn;
				outMesh.vertices[i2].norm += fn;
			}
			for(size_t i = baseVertex; i < outMesh.vertices.size(); i++) {
				float l = glm::length(outMesh.vertices[i].norm);
				outMesh.vertices[i].norm = (l > 1e-6f) ? (outMesh.vertices[i].norm / l) : Vec3f(0.f, -1.f, 0.f);
			}
		}
		
		GpuSubMesh sub = { };
		sub.firstIndex = firstIndex;
		sub.indexCount = indexCount;
		int gltfMatIdx = -1;
		if(const JsonValue * mv = prim.get("material")) {
			mv->asInt(gltfMatIdx);
		}
		resolveMaterialMapping(materialsArr, gltfMatIdx, hints, sub);
		outMesh.submeshes.push_back(sub);
	}
}

void traverseNode(const JsonValue & root, size_t nodeIdx, const glm::mat4 & parentMat,
                  const u8 * binData, size_t binSize,
                  const std::vector<GlbMaterialSlotHint> & hints,
                  GpuMeshOverride & outMesh, int depth) {
	if(depth > 32) {
		return;
	}
	const JsonValue * nodes = root.get("nodes");
	if(!nodes || nodes->type != JsonValue::Array || nodeIdx >= nodes->arrVal.size()) {
		return;
	}
	const JsonValue & node = nodes->arrVal[nodeIdx];
	glm::mat4 worldMat = parentMat * parseNodeMatrix(node);
	if(const JsonValue * mv = node.get("mesh")) {
		size_t meshIdx = 0;
		if(mv->asSize(meshIdx)) {
			appendMeshNode(root, meshIdx, worldMat, binData, binSize, hints, outMesh);
		}
	}
	if(const JsonValue * ch = node.get("children"); ch && ch->type == JsonValue::Array) {
		for(const JsonValue & childVal : ch->arrVal) {
			size_t childIdx = 0;
			if(childVal.asSize(childIdx)) {
				traverseNode(root, childIdx, worldMat, binData, binSize, hints, outMesh, depth + 1);
			}
		}
	}
}

} // namespace arx_glb_parser

std::shared_ptr<GpuMeshOverride> loadGlbMeshFromMemory(const void * data, size_t size,
                                                       const res::path & sourcePath,
                                                       const std::vector<GlbMaterialSlotHint> & materialHints) {
	using namespace arx_glb_parser;
	if(!data || size < 20) {
		return nullptr;
	}
	const u8 * bytes = static_cast<const u8 *>(data);
	const u32 magic = readLe32(bytes + 0);
	const u32 version = readLe32(bytes + 4);
	const u32 totalLen = readLe32(bytes + 8);
	if(magic != 0x46546C67u || version != 2u || totalLen < 20u || size_t(totalLen) > size) {
		return nullptr;
	}
	
	const char * jsonPtr = nullptr;
	size_t jsonLen = 0;
	const u8 * binPtr = nullptr;
	size_t binLen = 0;
	
	size_t off = 12;
	while(off + 8 <= size_t(totalLen)) {
		const u32 chunkLen = readLe32(bytes + off);
		const u32 chunkType = readLe32(bytes + off + 4);
		off += 8;
		if(size_t(chunkLen) > size_t(totalLen) - off) {
			return nullptr;
		}
		if(chunkType == 0x4E4F534Au && !jsonPtr) {
			jsonPtr = reinterpret_cast<const char *>(bytes + off);
			jsonLen = size_t(chunkLen);
		} else if(chunkType == 0x004E4942u && !binPtr) {
			binPtr = bytes + off;
			binLen = size_t(chunkLen);
		}
		off += size_t(chunkLen);
	}
	
	if(!jsonPtr || jsonLen == 0 || !binPtr || binLen == 0) {
		return nullptr;
	}
	
	JsonValue root;
	JsonParser parser(jsonPtr, jsonLen);
	if(!parser.parseValue(root) || root.type != JsonValue::Object) {
		return nullptr;
	}
	
	auto mesh = std::make_shared<GpuMeshOverride>();
	mesh->sourcePath = sourcePath;
	
	bool traversedScene = false;
	if(const JsonValue * scenes = root.get("scenes"); scenes && scenes->type == JsonValue::Array && !scenes->arrVal.empty()) {
		size_t sceneIdx = 0;
		if(const JsonValue * sc = root.get("scene")) {
			sc->asSize(sceneIdx);
		}
		if(sceneIdx < scenes->arrVal.size()) {
			if(const JsonValue * rootNodes = scenes->arrVal[sceneIdx].get("nodes");
			   rootNodes && rootNodes->type == JsonValue::Array) {
				traversedScene = true;
				for(const JsonValue & nv : rootNodes->arrVal) {
					size_t nodeIdx = 0;
					if(nv.asSize(nodeIdx)) {
						traverseNode(root, nodeIdx, glm::mat4(1.f), binPtr, binLen, materialHints, *mesh, 0);
					}
				}
			}
		}
	}
	if(!traversedScene) {
		if(const JsonValue * meshes = root.get("meshes"); meshes && meshes->type == JsonValue::Array) {
			for(size_t mi = 0; mi < meshes->arrVal.size(); mi++) {
				appendMeshNode(root, mi, glm::mat4(1.f), binPtr, binLen, materialHints, *mesh);
			}
		}
	}
	
	if(mesh->vertices.empty() || mesh->indices.empty() || mesh->submeshes.empty()) {
		return nullptr;
	}
	
	Vec3f bmin(std::numeric_limits<float>::max());
	Vec3f bmax(std::numeric_limits<float>::lowest());
	for(const GpuMeshVertex & v : mesh->vertices) {
		bmin = glm::min(bmin, v.pos);
		bmax = glm::max(bmax, v.pos);
	}
	mesh->localMin = bmin;
	mesh->localMax = bmax;
	mesh->gpuMeshId = g_nextGpuMeshId.fetch_add(1, std::memory_order_relaxed);
	return mesh;
}
