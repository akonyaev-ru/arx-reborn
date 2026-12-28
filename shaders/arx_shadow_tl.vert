#version 450

layout(location = 0) in vec4 in_posW;
layout(location = 1) in vec2 in_uv0;

layout(set = 1, binding = 0) uniform ShadowVsUniforms {
	mat4 lightViewProj;
	mat4 invCameraViewProj;
	vec4 viewportScale; // (2/W, -2/H, -1 + 1/W, 1 - 1/H)
} u;

layout(location = 0) out vec2 v_uv0;

void main() {
	v_uv0 = in_uv0;
	if(in_posW.w <= 1.05) {
		gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
		return;
	}
	vec4 clip;
	clip.x = u.viewportScale.x * in_posW.x + u.viewportScale.z * in_posW.w;
	clip.y = u.viewportScale.y * in_posW.y + u.viewportScale.w * in_posW.w;
	clip.z = in_posW.z;
	clip.w = in_posW.w;

	vec4 wp = u.invCameraViewProj * clip;
	float invW = (abs(wp.w) > 1e-5) ? (1.0 / wp.w) : 0.0;
	vec3 worldPos = wp.xyz * invW;
	gl_Position = u.lightViewProj * vec4(worldPos, 1.0);
}
