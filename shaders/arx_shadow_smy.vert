#version 450

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec2 in_uv0;

layout(set = 1, binding = 0) uniform ShadowVsUniforms {
	mat4 lightViewProj;
	mat4 invCameraViewProj;
	vec4 viewportScale;
} u;

layout(location = 0) out vec2 v_uv0;

void main() {
	v_uv0 = in_uv0;
	gl_Position = u.lightViewProj * vec4(in_pos, 1.0);
}
