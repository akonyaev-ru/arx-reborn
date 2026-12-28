#version 450

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv0;
layout(location = 2) in vec2 v_uv1;
layout(location = 3) in vec2 v_uv2;
layout(location = 4) in float v_fogDepth;

layout(set = 2, binding = 0) uniform sampler2D u_tex0;
layout(set = 2, binding = 1) uniform sampler2D u_tex1;
layout(set = 2, binding = 2) uniform sampler2D u_tex2;

layout(set = 3, binding = 0) uniform FsUniforms {
	vec4 fogColor;       // rgb = fog color, a = fog enabled (0 or 1)
	vec4 fogParams;      // x = fogStart, y = fogEnd, z = alphaThreshold (<0 disabled), w = gamma
	uvec4 stageColorOps; // x, y, z = TextureOp for stages 0..2; w = bitmask of intensity textures
	uvec4 stageAlphaOps; // x, y, z = TextureOp for stages 0..2; w = unused
} u;

layout(location = 0) out vec4 out_color;

// Matches TextureStage::TextureOp:
// 0 = OpDisable, 1 = OpSelectArg1, 2 = OpModulate, 3 = OpModulate2X, 4 = OpModulate4X
vec3 applyColorOp(uint op, vec3 prev, vec3 tex) {
	if(op == 1u) {
		return tex;
	} else if(op == 2u) {
		return prev * tex;
	} else if(op == 3u) {
		return clamp(prev * tex * 2.0, 0.0, 1.0);
	} else if(op == 4u) {
		return clamp(prev * tex * 4.0, 0.0, 1.0);
	}
	return prev;
}

float applyAlphaOp(uint op, float prev, float tex) {
	if(op == 1u) {
		return tex;
	} else if(op == 2u) {
		return prev * tex;
	} else if(op == 3u) {
		return clamp(prev * tex * 2.0, 0.0, 1.0);
	} else if(op == 4u) {
		return clamp(prev * tex * 4.0, 0.0, 1.0);
	}
	return prev;
}

vec3 srgbToLinear(vec3 c) {
	vec3 lo = c / 12.92;
	vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
	return mix(lo, hi, step(vec3(0.04045), c));
}

void main() {
	vec4 res = v_color;
	uint intensityMask = u.stageColorOps.w;

	if(u.stageColorOps.x != 0u || u.stageAlphaOps.x != 0u) {
		vec4 t0 = texture(u_tex0, v_uv0);
		if((intensityMask & 1u) != 0u) {
			t0 = vec4(t0.r, t0.r, t0.r, t0.r);
		}
		if(u.stageColorOps.x != 0u) {
			res.rgb = applyColorOp(u.stageColorOps.x, res.rgb, t0.rgb);
		}
		if(u.stageAlphaOps.x != 0u) {
			res.a = applyAlphaOp(u.stageAlphaOps.x, res.a, t0.a);
		}

		if(u.stageColorOps.y != 0u || u.stageAlphaOps.y != 0u) {
			vec4 t1 = texture(u_tex1, v_uv1);
			if((intensityMask & 2u) != 0u) {
				t1 = vec4(t1.r, t1.r, t1.r, t1.r);
			}
			if(u.stageColorOps.y != 0u) {
				res.rgb = applyColorOp(u.stageColorOps.y, res.rgb, t1.rgb);
			}
			if(u.stageAlphaOps.y != 0u) {
				res.a = applyAlphaOp(u.stageAlphaOps.y, res.a, t1.a);
			}

			if(u.stageColorOps.z != 0u || u.stageAlphaOps.z != 0u) {
				vec4 t2 = texture(u_tex2, v_uv2);
				if((intensityMask & 4u) != 0u) {
					t2 = vec4(t2.r, t2.r, t2.r, t2.r);
				}
				if(u.stageColorOps.z != 0u) {
					res.rgb = applyColorOp(u.stageColorOps.z, res.rgb, t2.rgb);
				}
				if(u.stageAlphaOps.z != 0u) {
					res.a = applyAlphaOp(u.stageAlphaOps.z, res.a, t2.a);
				}
			}
		}
	}

	if(u.fogParams.z >= 0.0 && res.a <= u.fogParams.z) {
		discard;
	}

	if(u.fogColor.a > 0.5) {
		float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
		float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
		res.rgb = mix(u.fogColor.rgb, res.rgb, factor);
	}

	// stageAlphaOps.w: 0 = LDR sRGB 2D/UI, 1 = Linear HDR 3D opaque/alpha, 2 = Linear HDR 3D additive/emissive
	uint hdrMode = u.stageAlphaOps.w;
	if(hdrMode != 0u) {
		vec3 lin = srgbToLinear(clamp(res.rgb, 0.0, 1.0));
		if(hdrMode == 2u) {
			// Additive fire, sparks, torch glow, and magic halos radiate into true HDR (>1.0) for Bloom
			float lum = dot(lin, vec3(0.2126, 0.7152, 0.0722));
			float boost = mix(1.35, 3.6, smoothstep(0.08, 0.70, lum));
			lin *= boost;
		}
		res.rgb = lin;
	}

	out_color = res;
}
