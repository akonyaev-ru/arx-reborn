#version 450

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec2 in_uv0;
layout(location = 3) in vec3 in_norm;

layout(set = 1, binding = 0) uniform VsUniforms {
	mat4 viewProj;
	mat4 view;
	mat4 invViewProj;
	vec4 viewportScale;
} u;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_uv0;
layout(location = 2) out vec2 v_uv1;
layout(location = 3) out vec2 v_uv2;
layout(location = 4) out float v_fogDepth;
layout(location = 5) out vec4 v_worldPos;
layout(location = 6) out vec3 v_normal;

void main() {
	vec4 worldPos = vec4(in_pos, 1.0);
	vec4 viewPos = u.view * worldPos;
	gl_Position = u.viewProj * worldPos;

	v_color = in_color;
	v_uv0 = in_uv0;
	v_uv1 = vec2(0.0);
	v_uv2 = vec2(0.0);
	v_fogDepth = abs(viewPos.z);
	v_worldPos = worldPos; // w = 1.0 marks level room geometry (.llf static base + per-pixel GPU dynamic lights)
	v_normal = in_norm;
}
