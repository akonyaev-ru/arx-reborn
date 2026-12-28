#version 450

layout(location = 0) in vec4 in_posW;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec2 in_uv0;
layout(location = 3) in vec3 in_norm;

layout(set = 1, binding = 0) uniform VsUniforms {
	mat4 viewProj;
	mat4 view;
	mat4 invViewProj;
	vec4 viewportScale; // (2/W, -2/H, -1 + 1/W, 1 - 1/H)
} u;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_uv0;
layout(location = 2) out vec2 v_uv1;
layout(location = 3) out vec2 v_uv2;
layout(location = 4) out float v_fogDepth;
layout(location = 5) out vec4 v_worldPos;
layout(location = 6) out vec3 v_normal;

void main() {
	vec4 clip;
	clip.x = u.viewportScale.x * in_posW.x + u.viewportScale.z * in_posW.w;
	clip.y = u.viewportScale.y * in_posW.y + u.viewportScale.w * in_posW.w;
	clip.z = in_posW.z;
	clip.w = in_posW.w;
	gl_Position = clip;

	float nLen2 = dot(in_norm, in_norm);
	if(in_posW.w > 1.05 && nLen2 > 0.01) {
		vec4 wp = u.invViewProj * clip;
		float invW = (abs(wp.w) > 1e-5) ? (1.0 / wp.w) : 0.0;
		// w = 2.0 marks 3D entities/NPCs with smooth world-space vertex normals for full per-pixel GPU lighting
		v_worldPos = vec4(wp.xyz * invW, (abs(wp.w) > 1e-5) ? 2.0 : 0.0);
	} else {
		v_worldPos = vec4(0.0);
	}

	v_color = in_color;
	v_uv0 = in_uv0;
	v_uv1 = vec2(0.0);
	v_uv2 = vec2(0.0);
	v_fogDepth = in_posW.w;
	v_normal = in_norm;
}
