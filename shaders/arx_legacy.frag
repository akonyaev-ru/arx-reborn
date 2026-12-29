#version 450

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv0;
layout(location = 2) in vec2 v_uv1;
layout(location = 3) in vec2 v_uv2;
layout(location = 4) in float v_fogDepth;
layout(location = 5) in vec4 v_worldPos;
layout(location = 6) in vec3 v_normal;

#ifndef ARX_ALPHA_CUTOUT
#define ARX_ALPHA_CUTOUT 1
#endif

layout(set = 2, binding = 0) uniform sampler2D u_tex0;
layout(set = 2, binding = 1) uniform sampler2D u_tex1;
layout(set = 2, binding = 2) uniform sampler2D u_tex2;
layout(set = 2, binding = 3) uniform sampler2D u_normalMap;
layout(set = 2, binding = 4) uniform sampler2D u_ormMap;
layout(set = 2, binding = 5) uniform sampler2DShadow u_shadowAtlas;

layout(set = 3, binding = 0) uniform FsUniforms {
	vec4 fogColor;       // rgb = fog color, a = fog enabled (0 or 1)
	vec4 fogParams;      // x = fogStart, y = fogEnd, z = alphaThreshold (<0 disabled), w = gamma
	uvec4 stageColorOps; // x, y, z = TextureOp for stages 0..2; w = bitmask (0..2 intensity, 3 normalMap, 4 ormMap, 5..7 surfaceKind, 8..10 hwSrgb, 11 bc5Normal)
	uvec4 stageAlphaOps; // x, y, z = TextureOp for stages 0..2; w = hdrMode (0=2D, 1=3D opaque/alpha, 2=3D additive)
} u;

struct GpuLight {
	vec4 posRadius; // xyz = world pos, w = falloff end radius
	vec4 colorInt;  // rgb = linear light color, w = intensity
	vec4 colorSrgb; // rgb = precomputed sRGB light color, w = unused
	vec4 meta;      // x = fallstart, y = isDynamic (1=dyn, 0=static), z = isVolumetric, w = shadowSlot (-1 or 0..3)
};

layout(set = 3, binding = 1) uniform LightUniforms {
	vec4 cameraPosAndCount; // xyz = camera world pos, w = active light count (0..32)
	vec4 pbrParams;         // x = enablePbr (1 or 0), y = specStrength, z = normalStrength, w = shadowStrength
	vec4 envTime;           // x = timeSec, y = waterStrength, z = lavaStrength, w = pcfRadiusTexels
	vec4 envSkyColor;       // rgb = upper hemisphere (-Y) linear radiance, w = envSpecStrength
	vec4 envHorizonColor;   // rgb = corridor horizon linear radiance, w = unused
	vec4 envGroundColor;    // rgb = floor bounce (+Y) linear radiance, w = unused
	vec4 shadowPosNear[4];  // xyz = shadow light world pos, w = near plane
	vec4 shadowFarEn[4];    // x = far plane, y = enabled (0/1), z = lightIndex, w = isDynamic
	GpuLight lights[32];
} uLights;

layout(location = 0) out vec4 out_color;

const float PI = 3.14159265359;

vec3 srgbToLinear(vec3 c) {
	vec3 lo = c / 12.92;
	vec3 hi = pow((max(c, vec3(0.0)) + 0.055) / 1.055, vec3(2.4));
	return mix(lo, hi, step(vec3(0.04045), c));
}

// Smoothly extends sRGB -> Linear above 1.0 without 8-bit clipByte255 saturation
vec3 srgbToLinearUnbounded(vec3 c) {
	vec3 clamped = srgbToLinear(clamp(c, vec3(0.0), vec3(1.0)));
	vec3 hdr = pow(max(c, vec3(1.0)), vec3(2.2));
	return mix(clamped, hdr, step(vec3(1.0), c));
}

vec3 linearToSrgb(vec3 c) {
	vec3 lo = c * 12.92;
	vec3 hi = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
	return mix(lo, hi, step(vec3(0.0031308), c));
}

// Legacy sRGB fixed-function stage op (used for 2D UI and multi-stage water/lava enviro overlays)
vec3 applyColorOpSrgb(uint op, vec3 prev, vec3 tex, bool clampOut) {
	if(op == 1u) {
		return tex;
	} else if(op == 2u) {
		return prev * tex;
	} else if(op == 3u) {
		vec3 v = prev * tex * 2.0;
		return clampOut ? clamp(v, 0.0, 1.0) : v;
	} else if(op == 4u) {
		vec3 v = prev * tex * 4.0;
		return clampOut ? clamp(v, 0.0, 1.0) : v;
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

float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// Exact UV-Jacobian tangent frame (OpenGL +X = +u right, +Y = -v up; handles mirrored UVs without seams)
mat3 cotangentFrame(vec3 N, vec3 p, vec2 uv) {
	vec3 dp1 = dFdx(p);
	vec3 dp2 = dFdy(p);
	vec2 duv1 = dFdx(uv);
	vec2 duv2 = dFdy(uv);

	float det = duv1.x * duv2.y - duv1.y * duv2.x;
	if(abs(det) < 1e-10) {
		vec3 up = (abs(N.y) < 0.99) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
		vec3 T0 = normalize(cross(up, N));
		vec3 B0 = cross(N, T0);
		return mat3(T0, B0, N);
	}
	float invDet = 1.0 / det;
	vec3 pu = (dp1 * duv2.y - dp2 * duv1.y) * invDet;
	vec3 pv = (dp2 * duv1.x - dp1 * duv2.x) * invDet;

	vec3 T = pu - N * dot(N, pu);
	vec3 B = (-pv) - N * dot(N, -pv);
	float tLen2 = dot(T, T);
	float bLen2 = dot(B, B);
	T = (tLen2 > 1e-12) ? (T * inversesqrt(tLen2)) : vec3(1.0, 0.0, 0.0);
	B = (bLen2 > 1e-12) ? (B * inversesqrt(bLen2)) : vec3(0.0, 1.0, 0.0);
	return mat3(T, B, N);
}

// Cook-Torrance GGX specular BRDF (pow-free Schlick approximation)
vec3 evalGGXSpecular(vec3 N, vec3 V, vec3 L, vec3 F0, float roughness, float NdotV, float NdotL) {
	vec3 H = normalize(V + L);
	float NdotH = max(dot(N, H), 0.0);
	float VdotH = max(dot(V, H), 0.0);

	float a = max(roughness * roughness, 0.02);
	float a2 = a * a;
	float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
	float D = a2 / (PI * denom * denom + 1e-6);

	float k = (roughness + 1.0);
	k = (k * k) * 0.125;
	float gv = NdotV / (NdotV * (1.0 - k) + k);
	float gl = NdotL / (NdotL * (1.0 - k) + k);
	float G = gv * gl;

	float omv = clamp(1.0 - VdotH, 0.0, 1.0);
	float omv2 = omv * omv;
	vec3 F = F0 + (1.0 - F0) * (omv2 * omv2 * omv);
	return (D * G * F) / (4.0 * NdotV * NdotL + 1e-4);
}

// Quad-coherent 4-tap hardware bilinear PCF lookup (16 effective depth comparisons, 100% 2x2 cache locality)
float sampleShadowAtlasPCF(int slot, vec3 worldPos, vec3 Ng) {
	if(slot < 0 || slot >= 4 || uLights.shadowFarEn[slot].y < 0.5) {
		return 1.0;
	}
	vec3 lightPos = uLights.shadowPosNear[slot].xyz;
	float zNear = uLights.shadowPosNear[slot].w;
	float zFar = uLights.shadowFarEn[slot].x;

	vec3 toLightRaw = lightPos - worldPos;
	float dist2Raw = dot(toLightRaw, toLightRaw);
	if(dist2Raw <= (zNear * 1.05) * (zNear * 1.05) || dist2Raw >= zFar * zFar) {
		return 1.0;
	}
	vec3 Ldir = toLightRaw * inversesqrt(dist2Raw);
	float slope = 1.0 - clamp(dot(Ng, Ldir), 0.0, 1.0);
	vec3 biasedPos = worldPos + Ng * (2.2 + 6.5 * slope) + Ldir * 1.8;

	vec3 v = biasedPos - lightPos;
	vec3 av = abs(v);
	float major = max(av.x, max(av.y, av.z));
	if(major <= zNear || major >= zFar) {
		return 1.0;
	}

	float faceIdx = 0.0;
	vec2 localUV = vec2(0.5);

	if(av.x >= av.y && av.x >= av.z) {
		if(v.x > 0.0) {
			faceIdx = 0.0;
			localUV = vec2(0.5 - 0.5 * (v.z / av.x), 0.5 - 0.5 * (v.y / av.x));
		} else {
			faceIdx = 1.0;
			localUV = vec2(0.5 + 0.5 * (v.z / av.x), 0.5 - 0.5 * (v.y / av.x));
		}
	} else if(av.y >= av.x && av.y >= av.z) {
		if(v.y > 0.0) {
			faceIdx = 2.0;
			localUV = vec2(0.5 + 0.5 * (v.x / av.y), 0.5 + 0.5 * (v.z / av.y));
		} else {
			faceIdx = 3.0;
			localUV = vec2(0.5 + 0.5 * (v.x / av.y), 0.5 - 0.5 * (v.z / av.y));
		}
	} else {
		if(v.z > 0.0) {
			faceIdx = 4.0;
			localUV = vec2(0.5 + 0.5 * (v.x / av.z), 0.5 - 0.5 * (v.y / av.z));
		} else {
			faceIdx = 5.0;
			localUV = vec2(0.5 - 0.5 * (v.x / av.z), 0.5 - 0.5 * (v.y / av.z));
		}
	}

	float expectedDepth = (zFar / max(zFar - zNear, 1.0)) * (1.0 - zNear / major);
	float refDepth = clamp(expectedDepth - (0.0008 + 0.0022 * slope), 0.0, 1.0);

	float r = uLights.envTime.w / 512.0;
	const vec2 offsets[4] = vec2[4](
		vec2(-0.55, -0.35),
		vec2( 0.35, -0.55),
		vec2(-0.35,  0.55),
		vec2( 0.55,  0.35)
	);

	float vis = 0.0;
	for(int k = 0; k < 4; k++) {
		vec2 sampleLocal = clamp(localUV + offsets[k] * r, vec2(0.003), vec2(0.997));
		vec2 atlasUV = vec2((faceIdx + sampleLocal.x) * (1.0 / 6.0), (float(slot) + sampleLocal.y) * 0.25);
		vis += texture(u_shadowAtlas, vec3(atlasUV, refDepth));
	}
	return vis * 0.25;
}

// Animated 4-octave isotropic world-space water ripple normal perturbation
vec3 evalWaterWaveNormal(vec3 W, vec3 Ng, float t) {
	vec2 p = W.xz * 0.052;
	float p1 = dot(p, vec2(1.15, 0.85)) + t * 2.0;
	float p2 = dot(p, vec2(-1.35, 0.78)) + t * 1.65 + 1.7;
	float p3 = dot(p, vec2(0.62, -1.95)) - t * 2.55 + 3.1;
	float p4 = dot(p, vec2(-2.25, -1.65)) + t * 3.25 + 0.9;

	float dx = cos(p1) * 1.15 * 0.34
	         + cos(p2) * (-1.35) * 0.30
	         + cos(p3) * 0.62 * 0.20
	         + cos(p4) * (-2.25) * 0.12;
	float dz = cos(p1) * 0.85 * 0.34
	         + cos(p2) * 0.78 * 0.30
	         + cos(p3) * (-1.95) * 0.20
	         + cos(p4) * (-1.65) * 0.12;

	float horiz = abs(Ng.y);
	vec3 wavePerturb = (horiz > 0.5)
		? vec3(dx * 0.11, 0.0, dz * 0.11)
		: vec3(dx * 0.08, (sin(p1) + sin(p2) + sin(p3) * 0.6) * 0.07, dz * 0.08);
	return normalize(Ng + wavePerturb);
}

float evalLavaFlow(vec3 W, float t) {
	vec2 p = W.xz * 0.018 + vec2(W.y * 0.012);
	float f1 = sin(p.x * 2.1 + t * 0.9 + sin(p.y * 1.7 - t * 0.6));
	float f2 = sin(p.y * 2.9 - t * 1.2 + cos(p.x * 2.3 + t * 0.7));
	float f3 = sin((p.x + p.y) * 4.5 + t * 1.6) * 0.4;
	return clamp(0.5 + 0.25 * (f1 + f2) + 0.15 * f3, 0.0, 1.0);
}

// 3-zone hemispherical room environment radiance (Note: in Arx world space, -Y is UP, +Y is DOWN)
vec3 sampleRoomEnv(vec3 R) {
	float up = clamp(-R.y, -1.0, 1.0);
	vec3 upper = mix(uLights.envHorizonColor.rgb, uLights.envSkyColor.rgb, smoothstep(0.0, 0.85, up));
	return mix(uLights.envGroundColor.rgb, upper, smoothstep(-0.85, 0.05, up));
}

vec4 sampleStageTex(sampler2D smp, vec2 uv, bool isIntensity, bool isHwSrgb, bool wantSrgb) {
	vec4 t = texture(smp, uv);
	if(isIntensity) {
		t = vec4(t.r, t.r, t.r, t.r);
	}
	if(wantSrgb && isHwSrgb) {
		t.rgb = linearToSrgb(t.rgb);
	} else if(!wantSrgb && !isHwSrgb) {
		t.rgb = srgbToLinear(t.rgb);
	}
	return t;
}

void main() {
	uint flagsMask = u.stageColorOps.w;
	uint surfaceKind = (flagsMask >> 5u) & 7u;
	uint hdrMode = u.stageAlphaOps.w;
	bool hasTex0 = (u.stageColorOps.x != 0u || u.stageAlphaOps.x != 0u);
	bool hasStage1 = (u.stageColorOps.y != 0u || u.stageAlphaOps.y != 0u);

	bool hwSrgb0 = (flagsMask & 256u) != 0u;
	bool hwSrgb1 = (flagsMask & 512u) != 0u;
	bool hwSrgb2 = (flagsMask & 1024u) != 0u;

	// 2D HUD / UI path (hdrMode == 0): exact sRGB fixed-function behavior
	if(hdrMode == 0u) {
		vec4 res = v_color;
		if(hasTex0) {
			vec4 t0 = sampleStageTex(u_tex0, v_uv0, (flagsMask & 1u) != 0u, hwSrgb0, true);
			if(u.stageColorOps.x != 0u) {
				res.rgb = applyColorOpSrgb(u.stageColorOps.x, res.rgb, t0.rgb, true);
			}
			if(u.stageAlphaOps.x != 0u) {
				res.a = applyAlphaOp(u.stageAlphaOps.x, res.a, t0.a);
			}
			if(hasStage1) {
				vec4 t1 = sampleStageTex(u_tex1, v_uv1, (flagsMask & 2u) != 0u, hwSrgb1, true);
				if(u.stageColorOps.y != 0u) {
					res.rgb = applyColorOpSrgb(u.stageColorOps.y, res.rgb, t1.rgb, true);
				}
				if(u.stageAlphaOps.y != 0u) {
					res.a = applyAlphaOp(u.stageAlphaOps.y, res.a, t1.a);
				}
				if(u.stageColorOps.z != 0u || u.stageAlphaOps.z != 0u) {
					vec4 t2 = sampleStageTex(u_tex2, v_uv2, (flagsMask & 4u) != 0u, hwSrgb2, true);
					if(u.stageColorOps.z != 0u) {
						res.rgb = applyColorOpSrgb(u.stageColorOps.z, res.rgb, t2.rgb, true);
					}
					if(u.stageAlphaOps.z != 0u) {
						res.a = applyAlphaOp(u.stageAlphaOps.z, res.a, t2.a);
					}
				}
			}
		}
#if ARX_ALPHA_CUTOUT
		if(u.fogParams.z >= 0.0 && res.a <= u.fogParams.z) {
			discard;
		}
#endif
		if(u.fogColor.a > 0.5) {
			float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
			float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
			res.rgb = mix(u.fogColor.rgb, res.rgb, factor);
		}
		out_color = res;
		return;
	}

	// 3D Linear HDR Scene Path
	vec2 sampleUv0 = v_uv0;
	if(hasTex0 && !hasStage1 && v_worldPos.w > 0.5 && uLights.pbrParams.x > 0.5) {
		float t = uLights.envTime.x;
		if(surfaceKind == 1u) {
			vec2 wp = v_worldPos.xz * 0.035;
			sampleUv0 += vec2(sin(wp.x + wp.y + t * 2.2), cos(wp.x * 1.3 - wp.y + t * 1.8)) * 0.010;
		} else if(surfaceKind == 2u) {
			vec2 wp = v_worldPos.xz * 0.018;
			sampleUv0 += vec2(sin(wp.y * 1.5 + t * 0.6), cos(wp.x * 1.5 - t * 0.45)) * 0.006;
		}
	}

	vec3 albedoLin = vec3(1.0);
	float outAlpha = v_color.a;
	vec3 vColorLin = srgbToLinear(v_color.rgb);
	float colorOpMul = (u.stageColorOps.x == 3u) ? 2.0 : ((u.stageColorOps.x == 4u) ? 4.0 : 1.0);

	// Multi-stage passes (water/lava enviro overlays) or untextured draws
	if(!hasTex0 || hasStage1) {
		vec3 combLin = vColorLin;
		if(hasTex0) {
			vec4 t0 = sampleStageTex(u_tex0, sampleUv0, (flagsMask & 1u) != 0u, hwSrgb0, false);
			if(u.stageColorOps.x != 0u) {
				combLin = applyColorOpSrgb(u.stageColorOps.x, combLin, t0.rgb, false);
			}
			if(u.stageAlphaOps.x != 0u) {
				outAlpha = applyAlphaOp(u.stageAlphaOps.x, outAlpha, t0.a);
			}
			if(hasStage1) {
				vec4 t1 = sampleStageTex(u_tex1, v_uv1, (flagsMask & 2u) != 0u, hwSrgb1, false);
				if(u.stageColorOps.y != 0u) {
					combLin = applyColorOpSrgb(u.stageColorOps.y, combLin, t1.rgb, false);
				}
				if(u.stageAlphaOps.y != 0u) {
					outAlpha = applyAlphaOp(u.stageAlphaOps.y, outAlpha, t1.a);
				}
				if(u.stageColorOps.z != 0u || u.stageAlphaOps.z != 0u) {
					vec4 t2 = sampleStageTex(u_tex2, v_uv2, (flagsMask & 4u) != 0u, hwSrgb2, false);
					if(u.stageColorOps.z != 0u) {
						combLin = applyColorOpSrgb(u.stageColorOps.z, combLin, t2.rgb, false);
					}
					if(u.stageAlphaOps.z != 0u) {
						outAlpha = applyAlphaOp(u.stageAlphaOps.z, outAlpha, t2.a);
					}
				}
			}
		}
#if ARX_ALPHA_CUTOUT
		if(u.fogParams.z >= 0.0 && outAlpha <= u.fogParams.z) {
			discard;
		}
#endif
		if(hdrMode == 2u) {
			float lum = dot(combLin, vec3(0.2126, 0.7152, 0.0722));
			// Keep multi-stage enviro sheen restrained, boost true fire/magic particles into Bloom
			float boost = hasStage1 ? 0.65 : mix(1.25, 3.2, smoothstep(0.08, 0.75, lum));
			combLin *= boost;
		}
		if(u.fogColor.a > 0.5) {
			float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
			float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
			// Additive overlays must attenuate toward 0 in fog rather than adding fogColor onto the background
			combLin = (hdrMode == 2u) ? (combLin * factor) : mix(srgbToLinear(u.fogColor.rgb), combLin, factor);
		}
		out_color = vec4(combLin, outAlpha);
		return;
	}

	// Single-stage 3D surface (rooms, NPCs, props, weapons, water, lava, particles)
	vec4 t0 = sampleStageTex(u_tex0, sampleUv0, (flagsMask & 1u) != 0u, hwSrgb0, false);
	albedoLin = t0.rgb;
	vec3 albedoSrgb = linearToSrgb(albedoLin);
	if(u.stageAlphaOps.x != 0u) {
		outAlpha = applyAlphaOp(u.stageAlphaOps.x, outAlpha, t0.a);
	}
#if ARX_ALPHA_CUTOUT
	if(u.fogParams.z >= 0.0 && outAlpha <= u.fogParams.z) {
		discard;
	}
#endif

	// Additive 3D fire / sparks / magic spells (attenuate cleanly by distance fog without additive fog boxes)
	if(hdrMode == 2u) {
		vec3 baseLin = (u.stageColorOps.x == 1u) ? albedoLin : (vColorLin * albedoLin * colorOpMul);
		float lum = dot(baseLin, vec3(0.2126, 0.7152, 0.0722));
		baseLin *= mix(1.25, 3.4, smoothstep(0.08, 0.75, lum));
		if(u.fogColor.a > 0.5) {
			float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
			float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
			baseLin *= factor;
		}
		out_color = vec4(baseLin, outAlpha);
		return;
	}

	// Unlit / POLY_GLOW / fallback screen-space 3D draws (v_worldPos.w < 0.5)
	if(uLights.pbrParams.x < 0.5 || v_worldPos.w < 0.5 || u.stageColorOps.x == 1u) {
		vec3 srgbProd = (u.stageColorOps.x == 1u) ? albedoSrgb : (v_color.rgb * albedoSrgb * colorOpMul);
		vec3 lin = srgbToLinearUnbounded(srgbProd);
		if(u.fogColor.a > 0.5) {
			float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
			float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
			lin = mix(srgbToLinear(u.fogColor.rgb), lin, factor);
		}
		out_color = vec4(lin, outAlpha);
		return;
	}

	// True Per-Pixel Linear HDR GPU Lighting + Smooth Vertex Normals + PBR + 4-Light PCF Shadows
	vec3 W = v_worldPos.xyz;
	bool isEntity = (v_worldPos.w > 1.5); // true for 3D NPCs & interactive objects, false for level rooms
	vec3 toCam = uLights.cameraPosAndCount.xyz - W;
	float camDist = max(length(toCam), 1e-4);
	vec3 V = toCam / camDist;

	vec3 Ng = cross(dFdx(W), dFdy(W));
	float ngLen2 = dot(Ng, Ng);
	if(ngLen2 > 1e-10) {
		Ng *= inversesqrt(ngLen2);
		if(dot(Ng, V) < 0.0) {
			Ng = -Ng;
		}
	} else {
		Ng = V;
	}

	float vNormLen = length(v_normal);
	vec3 N0 = (vNormLen > 1e-3) ? (v_normal / vNormLen) : Ng;
	// Double-sided polygons: orient smooth vertex normal toward camera hemisphere if needed
	if(dot(N0, Ng) < -0.25 && !isEntity) {
		N0 = -N0;
	}
	float entityDiffuseScale = isEntity ? clamp(vNormLen, 0.45, 1.0) : 1.0;

	bool hasNormalMap = (flagsMask & 8u) != 0u;
	bool hasOrmMap = (flagsMask & 16u) != 0u;
	bool isBc5Normal = (flagsMask & 2048u) != 0u;
	float albedoLum = dot(albedoLin, vec3(0.2126, 0.7152, 0.0722));
	float t = uLights.envTime.x;

	vec3 N = N0;
	if(surfaceKind == 1u) {
		N = evalWaterWaveNormal(W, N0, t);
	} else if(hasNormalMap) {
		vec3 nSample = texture(u_normalMap, v_uv0).xyz;
		vec2 nxy = nSample.xy * 2.0 - 1.0;
		float nz = isBc5Normal ? sqrt(max(1.0 - dot(nxy, nxy), 0.0)) : (nSample.z * 2.0 - 1.0);
		vec3 nTan = normalize(vec3(nxy * uLights.pbrParams.z, nz));
		mat3 TBN = cotangentFrame(N0, W, v_uv0);
		N = normalize(TBN * nTan);
	}

	float matAo = 1.0;
	float roughness = 0.84;
	float metallic = 0.0;
	if(surfaceKind == 1u) {
		roughness = 0.14;
	} else if(surfaceKind == 2u) {
		roughness = 0.88;
	} else if(hasOrmMap) {
		vec3 orm = texture(u_ormMap, v_uv0).rgb;
		// Keep flat stone/wood faces at neutral 1.0 exposure while darkening mortar crevices
		matAo = clamp(mix(1.0, orm.r * 1.08, 0.65), 0.58, 1.03);
		roughness = clamp(orm.g, 0.10, 0.96);
		metallic = clamp(orm.b, 0.0, 1.0);
	} else if(surfaceKind == 3u) {
		roughness = clamp(mix(0.46, 0.70, smoothstep(0.02, 0.35, albedoLum)), 0.40, 0.76);
		metallic = 0.55;
	} else if(surfaceKind == 4u) {
		roughness = clamp(mix(0.24, 0.48, smoothstep(0.02, 0.40, albedoLum)), 0.18, 0.56);
	} else {
		roughness = clamp(mix(0.76, 0.93, smoothstep(0.02, 0.40, albedoLum)), 0.68, 0.95);
	}

	vec3 F0 = (surfaceKind == 1u) ? vec3(0.025) : mix(vec3(0.04), albedoLin, metallic);

	// Accumulate diffuse illumination in Arx Fatalis's calibrated light domain (matching Light.cpp
	// ApplyTileLights 0.425 and ApplyLight 0.85), then lift without 8-bit clipping into unbounded Linear HDR!
	vec3 irradSrgb = v_color.rgb;

	int lightCount = int(uLights.cameraPosAndCount.w + 0.5);
	float shadowStr = uLights.pbrParams.w;
	float NdotV = max(dot(N, V), 1e-4);
	bool wantSpec = (surfaceKind != 2u) && (uLights.pbrParams.y > 0.01);
	vec3 specAccum = vec3(0.0);

	for(int i = 0; i < 32; i++) {
		if(i >= lightCount) {
			break;
		}
		vec3 toLight = uLights.lights[i].posRadius.xyz - W;
		float radius = max(uLights.lights[i].posRadius.w, 1.0);
		float dist2 = dot(toLight, toLight);
		if(dist2 >= radius * radius || dist2 < 1e-4) {
			continue;
		}
		float invDist = inversesqrt(dist2);
		float dist = dist2 * invDist;
		vec3 L = toLight * invDist;

		float N0dotL = dot(N0, L);
		float rawNdotL = dot(N, L);
		float NdotL = max(rawNdotL, 0.0);
		// Prevent normal map from catching light from behind a wall polygon
		float geomHorizon = smoothstep(-0.18, 0.08, N0dotL);
		NdotL *= geomHorizon;
		if(N0dotL <= -0.20 && NdotL <= 0.0) {
			continue;
		}

		bool isDyn = (uLights.lights[i].meta.y > 0.5);
		// Static .llf lights without normal map or active specular contribute 0 (already baked in v_color.rgb)
		if(!isEntity && !isDyn && !hasNormalMap && (!wantSpec || NdotL <= 0.0)) {
			continue;
		}

		float fallstart = uLights.lights[i].meta.x;
		float rawAtt = (dist <= fallstart) ? 1.0 : clamp((radius - dist) / max(radius - fallstart, 1.0), 0.0, 1.0);
		float att = rawAtt * smoothstep(0.0, 0.06, rawAtt);
		if(att <= 0.002) {
			continue;
		}

		int shadowSlot = (uLights.lights[i].meta.w >= -0.2) ? int(uLights.lights[i].meta.w + 0.5) : -1;
		float vis = 1.0;
		if(shadowSlot >= 0 && shadowStr > 0.01 && (NdotL > 0.0 || hasNormalMap)) {
			float rawVis = sampleShadowAtlasPCF(shadowSlot, W, Ng);
			vis = mix(1.0, rawVis, shadowStr);
		}

		vec3 lightColLin = uLights.lights[i].colorInt.rgb;
		vec3 lightColSrgb = uLights.lights[i].colorSrgb.rgb;
		float intensity = uLights.lights[i].colorInt.w;

		if(isEntity) {
			// 3D NPCs & props: calibrated for 32-light GPU accumulation (vs legacy 4-light cap) so skin tones never oversaturate
			if(NdotL > 0.0) {
				irradSrgb += lightColSrgb * (intensity * 0.62 * entityDiffuseScale * NdotL * att * vis);
			}
		} else if(isDyn) {
			// Level rooms: matches ApplyTileLights (0.85 * 0.5 = 0.425), now per-pixel + normal-mapped + shadowed!
			if(NdotL > 0.0) {
				irradSrgb += lightColSrgb * (intensity * 0.44 * NdotL * att * vis);
			}
		} else {
			// Level rooms, static .llf light: diffuse AND raytraced static shadows are already baked in v_color.rgb!
			// Only sculpt static-lit surfaces with 4x normal-map directional relief delta (never double-darken .llf shadows)
			if(hasNormalMap) {
				float deltaN = NdotL - max(N0dotL, 0.0);
				irradSrgb = max(irradSrgb + lightColSrgb * (intensity * 0.34 * deltaN * att * vis), vec3(0.0));
			}
		}

		// Cook-Torrance GGX specular reflection in true Linear HDR (never applied to self-emissive lava)
		if(wantSpec && NdotL > 0.0 && vis > 0.01) {
			float linAtt = rawAtt * rawAtt;
			vec3 spec = min(evalGGXSpecular(N, V, L, F0, roughness, NdotV, NdotL), vec3(0.85));
			specAccum += spec * lightColLin * (intensity * linAtt * NdotL * vis);
		}
	}

	// Exact piecewise-sRGB homomorphic lift into unbounded Linear HDR:
	// Preserves 100% of Arkane's midtone/shadow exposure (no double +0.055/12.92 sRGB toe crush!)
	// while keeping UNORM_SRGB hardware linear mipmaps, >1.0 HDR highlights, and Linear GGX specular.
	if(isEntity) {
		irradSrgb = irradSrgb / (vec3(1.0) + max(irradSrgb - vec3(0.75), vec3(0.0)) * 0.40);
	}
	vec3 diffuseLin = srgbToLinearUnbounded(albedoSrgb * irradSrgb * colorOpMul);

	float surfaceSpecScale = (surfaceKind == 2u) ? 0.0
	                       : ((surfaceKind == 1u) ? 0.95
	                       : ((surfaceKind == 4u || hasOrmMap) ? 0.65
	                       : ((surfaceKind == 3u) ? 0.48 : 0.22)));

	// 3-zone Hemispherical Room Environment Specular (SH / Fake IBL):
	// Gives steel helmets, chainmail, blades, shields, and damp dungeon stone natural ambient room luster
	// outside direct torch cones while gating by local irradSrgb so unlit pitch-black rooms remain dark.
	vec3 R = reflect(-V, N);
	float omvEnv = clamp(1.0 - NdotV, 0.0, 1.0);
	float omvEnv2 = omvEnv * omvEnv;
	float omvEnv5 = omvEnv2 * omvEnv2 * omvEnv;
	float irradPeak = max(irradSrgb.r, max(irradSrgb.g, irradSrgb.b));
	float localRoomVis = clamp(irradPeak * 1.65 + 0.04, 0.03, 1.25);

	vec3 envSpec = vec3(0.0);
	if(wantSpec && surfaceKind != 1u && uLights.envSkyColor.w > 0.01) {
		float gloss = 1.0 - roughness;
		vec3 F_env = F0 + (max(vec3(gloss), F0) - F0) * omvEnv5;
		vec3 envRadiance = mix(uLights.envHorizonColor.rgb, sampleRoomEnv(R), clamp(gloss * 1.15, 0.0, 1.0));
		float horizonFade = clamp(1.0 + dot(R, N0), 0.15, 1.0);
		float specAo = clamp(matAo * matAo + gloss * 0.20, 0.0, 1.0);
		float envWeight = mix(0.14, 1.12, metallic) * (gloss * 0.80 + 0.20) * horizonFade * specAo * localRoomVis;
		envSpec = envRadiance * F_env * (envWeight * uLights.pbrParams.y * uLights.envSkyColor.w);
	}

	vec3 lin = diffuseLin * matAo * (1.0 - metallic * 0.22)
	         + specAccum * (uLights.pbrParams.y * surfaceSpecScale)
	         + envSpec;

	// Water 2.0 (live 3-zone room reflection + Beer-Lambert depth/grazing absorption) & Lava HDR magma glow
	if(surfaceKind == 1u && uLights.envTime.y > 0.5) {
		float fresnel = 0.025 + 0.975 * omvEnv5;
		vec3 shallowTint = vec3(0.80, 0.96, 0.98);
		vec3 deepGrazingTint = vec3(0.34, 0.64, 0.72);
		vec3 waterAbsorption = mix(deepGrazingTint, shallowTint, clamp(NdotV, 0.0, 1.0));
		vec3 roomReflect = sampleRoomEnv(R) * clamp(localRoomVis * 1.15, 0.14, 1.35);
		float waveCrest = clamp((N.x * N.x + N.z * N.z) * 6.5, 0.0, 1.0);
		vec3 waterSheen = roomReflect * mix(0.85, 1.25, waveCrest);
		lin = lin * mix(waterAbsorption, vec3(1.0), 0.28) * (1.0 - fresnel * 0.45)
		    + waterSheen * (fresnel * 0.92);
	} else if(surfaceKind == 2u && uLights.envTime.z > 0.5) {
		// Additive emissive HDR magma glow proportional to the original lava texture's hot fissures (zero texture overwrite!)
		float flow = evalLavaFlow(W, t);
		float heat = clamp(albedoLum * 1.4 + (albedoSrgb.r - albedoSrgb.b) * 0.55, 0.0, 1.0);
		float moltenMask = smoothstep(0.22, 0.78, heat * (0.82 + 0.32 * flow));
		vec3 emissiveMagma = albedoLin * mix(1.4, 3.4, moltenMask) * vec3(1.25, 0.72, 0.25);
		lin = mix(lin * 0.75, lin + emissiveMagma, moltenMask);
	}

	// Level distance fog in linear HDR
	if(u.fogColor.a > 0.5) {
		float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
		float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
		lin = mix(srgbToLinear(u.fogColor.rgb), lin, factor);
	}

	out_color = vec4(lin, outAlpha);
}
