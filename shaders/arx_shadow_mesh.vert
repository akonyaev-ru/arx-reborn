#version 450

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_norm;
layout(location = 2) in vec2 in_uv0;

layout(set = 1, binding = 0) uniform ShadowMeshVsUniforms {
	mat4 lightViewProj;
	mat4 model;
} u;

layout(location = 0) out vec2 v_uv0;

void main() {
	gl_Position = u.lightViewProj * (u.model * vec4(in_pos, 1.0));
	v_uv0 = in_uv0;
}
