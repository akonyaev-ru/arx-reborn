#version 450

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_norm;
layout(location = 2) in vec2 in_uv0;

layout(set = 1, binding = 0) uniform MeshVsUniforms {
	mat4 viewProj;
	mat4 view;
	mat4 model;
	vec4 colorFactor;     // rgb = ambient/tint color, a = alpha (1.0 or transparency)
	vec4 colorTermFlags;  // rgb = additive highlight term, w = >1.5 unlit/glow else diffuseScale [0.45..1.0]
} u;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_uv0;
layout(location = 2) out vec2 v_uv1;
layout(location = 3) out vec2 v_uv2;
layout(location = 4) out float v_fogDepth;
layout(location = 5) out vec4 v_worldPos;
layout(location = 6) out vec3 v_normal;

void main() {
	vec4 worldPos = u.model * vec4(in_pos, 1.0);
	gl_Position = u.viewProj * worldPos;

	bool isUnlit = (u.colorTermFlags.w > 1.5);
	vec3 wn = mat3(u.model) * in_norm;
	float nLen2 = dot(wn, wn);
	wn = (nLen2 > 1e-10) ? (wn * inversesqrt(nLen2)) : vec3(0.0, -1.0, 0.0);

	v_color = vec4(clamp(u.colorFactor.rgb + u.colorTermFlags.rgb, 0.0, 4.0), u.colorFactor.a);
	v_uv0 = in_uv0;
	v_uv1 = vec2(0.0);
	v_uv2 = vec2(0.0);
	v_fogDepth = abs((u.view * worldPos).z);
	// w = 2.0 marks 3D entities/weapons for full per-pixel 32-light GGX PBR + hemispherical IBL + shadows
	v_worldPos = vec4(worldPos.xyz, isUnlit ? 0.0 : 2.0);
	v_normal = isUnlit ? vec3(0.0) : (wn * clamp(u.colorTermFlags.w, 0.45, 1.0));
}
