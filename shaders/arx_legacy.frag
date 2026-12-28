#version 450

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv0;
layout(location = 2) in vec2 v_uv1;
layout(location = 3) in vec2 v_uv2;
layout(location = 4) in float v_fogDepth;
layout(location = 5) in vec4 v_worldPos;

layout(set = 2, binding = 0) uniform sampler2D u_tex0;
layout(set = 2, binding = 1) uniform sampler2D u_tex1;
layout(set = 2, binding = 2) uniform sampler2D u_tex2;
layout(set = 2, binding = 3) uniform sampler2D u_normalMap;
layout(set = 2, binding = 4) uniform sampler2D u_ormMap;
layout(set = 2, binding = 5) uniform sampler2D u_shadowAtlas;

layout(set = 3, binding = 0) uniform FsUniforms {
	vec4 fogColor;       // rgb = fog color, a = fog enabled (0 or 1)
	vec4 fogParams;      // x = fogStart, y = fogEnd, z = alphaThreshold (<0 disabled), w = gamma
	uvec4 stageColorOps; // x, y, z = TextureOp for stages 0..2; w = bitmask (0..2 intensity, 3 normalMap, 4 ormMap)
	uvec4 stageAlphaOps; // x, y, z = TextureOp for stages 0..2; w = hdrMode (0=2D, 1=3D opaque/alpha, 2=3D additive)
} u;

struct GpuLight {
	vec4 posRadius; // xyz = world pos, w = falloff end radius
	vec4 colorInt;  // rgb = linear light color, w = intensity
};

layout(set = 3, binding = 1) uniform LightUniforms {
	vec4 cameraPosAndCount; // xyz = camera world pos, w = active light count (0..16)
	vec4 pbrParams;         // x = enablePbr (1 or 0), y = specStrength, z = reliefStrength, w = shadowStrength
	vec4 envTime;           // x = timeSec, y = waterStrength, z = lavaStrength, w = unused
	vec4 shadowPosNear[2];  // xyz = shadow light world pos, w = near plane
	vec4 shadowMeta[2];     // x = far plane, y = enabled (0/1), z = lightIndex (-1 if none), w = pcfRadiusTexels
	GpuLight lights[16];
} uLights;

layout(location = 0) out vec4 out_color;

const float PI = 3.14159265359;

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

float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// Christian Schuler cotangent frame for tangent-space normal mapping without vertex tangents
mat3 cotangentFrame(vec3 N, vec3 p, vec2 uv) {
	vec3 dp1 = dFdx(p);
	vec3 dp2 = dFdy(p);
	vec2 duv1 = dFdx(uv);
	vec2 duv2 = dFdy(uv);

	vec3 dp2perp = cross(dp2, N);
	vec3 dp1perp = cross(N, dp1);
	vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
	vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;

	float invmax = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-8);
	return mat3(T * invmax, B * invmax, N);
}

// Cook-Torrance GGX specular BRDF
vec3 evalGGXSpecular(vec3 N, vec3 V, vec3 L, vec3 F0, float roughness) {
	vec3 H = normalize(V + L);
	float NdotV = max(dot(N, V), 1e-4);
	float NdotL = max(dot(N, L), 0.0);
	float NdotH = max(dot(N, H), 0.0);
	float VdotH = max(dot(V, H), 0.0);

	float a = max(roughness * roughness, 0.015);
	float a2 = a * a;
	float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
	float D = a2 / (PI * denom * denom + 1e-6);

	float k = (roughness + 1.0);
	k = (k * k) * 0.125;
	float gv = NdotV / (NdotV * (1.0 - k) + k);
	float gl = NdotL / (NdotL * (1.0 - k) + k);
	float G = gv * gl;

	vec3 F = F0 + (1.0 - F0) * pow(clamp(1.0 - VdotH, 0.0, 1.0), 5.0);
	return (D * G * F) / (4.0 * NdotV * NdotL + 1e-4);
}

// 9-tap rotated Poisson-disk PCF soft shadow lookup in 6-face 2D shadow atlas (3x4 tiles of 512x512)
float sampleShadowAtlasPCF(int slot, vec3 worldPos, vec3 Ng) {
	if(uLights.shadowMeta[slot].y < 0.5) {
		return 1.0;
	}
	vec3 lightPos = uLights.shadowPosNear[slot].xyz;
	float zNear = uLights.shadowPosNear[slot].w;
	float zFar = uLights.shadowMeta[slot].x;

	// Normal offset bias avoids self-shadowing acne on angled stone masonry
	vec3 toLightRaw = lightPos - worldPos;
	float distRaw = length(toLightRaw);
	if(distRaw <= zNear * 1.05 || distRaw >= zFar) {
		return 1.0;
	}
	vec3 Ldir = toLightRaw / distRaw;
	float slope = 1.0 - clamp(dot(Ng, Ldir), 0.0, 1.0);
	vec3 biasedPos = worldPos + Ng * (2.5 + 7.5 * slope) + Ldir * 2.0;

	vec3 v = biasedPos - lightPos;
	vec3 av = abs(v);
	float major = max(av.x, max(av.y, av.z));
	if(major <= zNear || major >= zFar) {
		return 1.0;
	}

	float col = 0.0;
	float row = 0.0;
	vec2 localUV = vec2(0.5);

	if(av.x >= av.y && av.x >= av.z) {
		if(v.x > 0.0) {
			col = 0.0; row = 0.0;
			localUV = vec2(0.5 - 0.5 * (v.z / av.x), 0.5 - 0.5 * (v.y / av.x));
		} else {
			col = 1.0; row = 0.0;
			localUV = vec2(0.5 + 0.5 * (v.z / av.x), 0.5 - 0.5 * (v.y / av.x));
		}
	} else if(av.y >= av.x && av.y >= av.z) {
		if(v.y > 0.0) {
			col = 2.0; row = 0.0;
			localUV = vec2(0.5 + 0.5 * (v.x / av.y), 0.5 + 0.5 * (v.z / av.y));
		} else {
			col = 0.0; row = 1.0;
			localUV = vec2(0.5 + 0.5 * (v.x / av.y), 0.5 - 0.5 * (v.z / av.y));
		}
	} else {
		if(v.z > 0.0) {
			col = 1.0; row = 1.0;
			localUV = vec2(0.5 + 0.5 * (v.x / av.z), 0.5 - 0.5 * (v.y / av.z));
		} else {
			col = 2.0; row = 1.0;
			localUV = vec2(0.5 - 0.5 * (v.x / av.z), 0.5 - 0.5 * (v.y / av.z));
		}
	}

	float expectedDepth = (zFar / max(zFar - zNear, 1.0)) * (1.0 - zNear / major);
	float depthBias = 0.0008 + 0.0022 * slope;

	const vec2 poisson[9] = vec2[9](
		vec2( 0.000,  0.000),
		vec2(-0.613,  0.627),
		vec2( 0.753,  0.131),
		vec2(-0.146, -0.857),
		vec2( 0.340, -0.587),
		vec2(-0.841, -0.251),
		vec2( 0.185,  0.892),
		vec2(-0.320,  0.220),
		vec2( 0.540,  0.610)
	);

	float angle = ign(gl_FragCoord.xy) * 6.2831853;
	float ca = cos(angle);
	float sa = sin(angle);
	mat2 rot = mat2(ca, -sa, sa, ca);

	float pcfRadius = uLights.shadowMeta[slot].w / 512.0;
	float vis = 0.0;
	for(int k = 0; k < 9; k++) {
		vec2 sampleLocal = clamp(localUV + (rot * poisson[k]) * pcfRadius, vec2(0.003), vec2(0.997));
		vec2 atlasUV = vec2((col + sampleLocal.x) / 3.0, (float(slot) * 2.0 + row + sampleLocal.y) / 4.0);
		float d = texture(u_shadowAtlas, atlasUV).r;
		vis += (expectedDepth - depthBias <= d) ? 1.0 : 0.0;
	}
	return vis / 9.0;
}

// Animated 4-octave isotropic world-space water ripple normal perturbation (subterranean cavern waves)
vec3 evalWaterWaveNormal(vec3 W, vec3 Ng, float t) {
	vec2 p = W.xz * 0.052;
	float p1 = dot(p, vec2(1.15, 0.85)) + t * 2.0;
	float p2 = dot(p, vec2(-1.35, 0.78)) + t * 1.65 + 1.7;
	float p3 = dot(p, vec2(0.62, -1.95)) - t * 2.55 + 3.1;
	float p4 = dot(p, vec2(-2.25, -1.65)) + t * 3.25 + 0.9;

	float dx = cos(p1) * 1.15 * 0.36
	         + cos(p2) * (-1.35) * 0.32
	         + cos(p3) * 0.62 * 0.22
	         + cos(p4) * (-2.25) * 0.14;
	float dz = cos(p1) * 0.85 * 0.36
	         + cos(p2) * 0.78 * 0.32
	         + cos(p3) * (-1.95) * 0.22
	         + cos(p4) * (-1.65) * 0.14;

	float horiz = abs(Ng.y);
	vec3 wavePerturb = (horiz > 0.5)
		? vec3(dx * 0.12, 0.0, dz * 0.12)
		: vec3(dx * 0.09, (sin(p1) + sin(p2) + sin(p3) * 0.6) * 0.08, dz * 0.09);
	return normalize(Ng + wavePerturb);
}

// Procedural molten magma flow pulse for HDR lava fissures
float evalLavaFlow(vec3 W, float t) {
	vec2 p = W.xz * 0.018 + vec2(W.y * 0.012);
	float f1 = sin(p.x * 2.1 + t * 0.9 + sin(p.y * 1.7 - t * 0.6));
	float f2 = sin(p.y * 2.9 - t * 1.2 + cos(p.x * 2.3 + t * 0.7));
	float f3 = sin((p.x + p.y) * 4.5 + t * 1.6) * 0.4;
	return clamp(0.5 + 0.25 * (f1 + f2) + 0.15 * f3, 0.0, 1.0);
}

void main() {
	vec4 res = v_color;
	vec3 albedoSrgb = vec3(1.0);
	bool hasTex0 = (u.stageColorOps.x != 0u || u.stageAlphaOps.x != 0u);
	uint flagsMask = u.stageColorOps.w;
	uint surfaceKind = (flagsMask >> 5u) & 7u;

	if(hasTex0) {
		vec2 sampleUv0 = v_uv0;
		// Subtle shader-driven UV ripple distortion on water & lava surfaces
		if(u.stageAlphaOps.w != 0u && v_worldPos.w > 0.5 && uLights.pbrParams.x > 0.5) {
			float t = uLights.envTime.x;
			if(surfaceKind == 1u) {
				vec2 wp = v_worldPos.xz * 0.035;
				sampleUv0 += vec2(sin(wp.x + wp.y + t * 2.4), cos(wp.x * 1.3 - wp.y + t * 1.9)) * 0.012;
			} else if(surfaceKind == 2u) {
				vec2 wp = v_worldPos.xz * 0.018;
				sampleUv0 += vec2(sin(wp.y * 1.5 + t * 0.7), cos(wp.x * 1.5 - t * 0.5)) * 0.010;
			}
		}
		vec4 t0 = texture(u_tex0, sampleUv0);
		if((flagsMask & 1u) != 0u) {
			t0 = vec4(t0.r, t0.r, t0.r, t0.r);
		}
		albedoSrgb = t0.rgb;
		if(u.stageColorOps.x != 0u) {
			res.rgb = applyColorOp(u.stageColorOps.x, res.rgb, t0.rgb);
		}
		if(u.stageAlphaOps.x != 0u) {
			res.a = applyAlphaOp(u.stageAlphaOps.x, res.a, t0.a);
		}

		if(u.stageColorOps.y != 0u || u.stageAlphaOps.y != 0u) {
			vec4 t1 = texture(u_tex1, v_uv1);
			if((flagsMask & 2u) != 0u) {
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
				if((flagsMask & 4u) != 0u) {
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

	// stageAlphaOps.w: 0 = LDR sRGB 2D/UI, 1 = Linear HDR 3D opaque/alpha, 2 = Linear HDR 3D additive/emissive
	uint hdrMode = u.stageAlphaOps.w;

	if(hdrMode == 0u) {
		if(u.fogColor.a > 0.5) {
			float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
			float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
			res.rgb = mix(u.fogColor.rgb, res.rgb, factor);
		}
		out_color = res;
		return;
	}

	vec3 lin = srgbToLinear(clamp(res.rgb, 0.0, 1.0));

	if(hdrMode == 2u) {
		// Additive fire, sparks, torch glow, and magic halos radiate into true HDR (>1.0) for Bloom
		float lum = dot(lin, vec3(0.2126, 0.7152, 0.0722));
		float boost = mix(1.35, 3.6, smoothstep(0.08, 0.70, lum));
		lin *= boost;
	} else if(uLights.pbrParams.x > 0.5 && v_worldPos.w > 0.5 && hasTex0) {
		// Physically-based GPU normal relief + Cook-Torrance GGX specular + dynamic PCF shadows from hero torches
		vec3 W = v_worldPos.xyz;
		vec3 V = normalize(uLights.cameraPosAndCount.xyz - W);
		vec3 dpx = dFdx(W);
		vec3 dpy = dFdy(W);
		vec3 Ng = cross(dpx, dpy);
		float ngLen2 = dot(Ng, Ng);

		if(ngLen2 > 1e-10) {
			Ng *= inversesqrt(ngLen2);
			if(dot(Ng, V) < 0.0) {
				Ng = -Ng;
			}

			bool hasNormalMap = (flagsMask & 8u) != 0u;
			bool hasOrmMap = (flagsMask & 16u) != 0u;
			vec3 albedoLin = srgbToLinear(clamp(albedoSrgb, 0.0, 1.0));
			float albedoLum = dot(albedoLin, vec3(0.2126, 0.7152, 0.0722));
			float t = uLights.envTime.x;

			vec3 N = Ng;
			if(surfaceKind == 1u) {
				// Animated subterranean water ripples
				N = evalWaterWaveNormal(W, Ng, t);
			} else if(hasNormalMap) {
				vec3 nTan = texture(u_normalMap, v_uv0).xyz * 2.0 - 1.0;
				nTan.xy *= uLights.pbrParams.z;
				nTan = normalize(nTan);
				mat3 TBN = cotangentFrame(Ng, W, v_uv0);
				N = normalize(TBN * nTan);
			} else {
				float h = dot(albedoSrgb, vec3(0.299, 0.587, 0.114));
				float dHx = dFdx(h);
				float dHy = dFdy(h);
				vec3 r1 = cross(dpy, Ng);
				vec3 r2 = cross(Ng, dpx);
				float det = dot(dpx, r1);
				if(abs(det) > 1e-7) {
					vec3 surfGrad = sign(det) * (dHx * r1 + dHy * r2) / max(abs(det), 1e-4);
					N = normalize(Ng - surfGrad * 0.28);
				}
			}

			float matAo = 1.0;
			float roughness = 0.72;
			float metallic = 0.0;
			if(surfaceKind == 1u) {
				// Smooth subterranean water surface for natural torchlight shimmer & Fresnel reflections
				roughness = 0.14;
				metallic = 0.0;
			} else if(surfaceKind == 2u) {
				// Volcanic crust vs molten fissures
				roughness = mix(0.90, 0.42, smoothstep(0.18, 0.55, albedoLum));
				metallic = 0.0;
			} else if(hasOrmMap) {
				vec3 orm = texture(u_ormMap, v_uv0).rgb;
				matAo = mix(1.0, orm.r, 0.75);
				roughness = clamp(orm.g, 0.08, 0.96);
				metallic = clamp(orm.b, 0.0, 1.0);
			} else if(surfaceKind == 3u) {
				// Weathered medieval forged iron, weapons, grates, dwarven steel (satin patina, no chrome glare)
				roughness = clamp(mix(0.48, 0.72, smoothstep(0.05, 0.50, albedoLum)), 0.42, 0.78);
				metallic = 0.52;
			} else if(surfaceKind == 4u) {
				// Wet stone & Dragon Ice caves
				roughness = clamp(mix(0.24, 0.48, smoothstep(0.05, 0.55, albedoLum)), 0.18, 0.58);
				metallic = 0.0;
			} else {
				// Matte medieval stone, wood, fabric — avoids harsh plastic/white glare on low-res textures
				roughness = clamp(mix(0.72, 0.92, smoothstep(0.05, 0.55, albedoLum)), 0.62, 0.95);
			}

			vec3 F0 = (surfaceKind == 1u) ? vec3(0.025) : mix(vec3(0.04), albedoLin, metallic);
			float baseLum = dot(lin, vec3(0.2126, 0.7152, 0.0722));
			float illumGate = (surfaceKind == 1u) ? smoothstep(0.002, 0.04, baseLum) : smoothstep(0.008, 0.09, baseLum);

			int lightCount = int(uLights.cameraPosAndCount.w + 0.5);
			int shadowIdx0 = int(uLights.shadowMeta[0].z + 0.5);
			int shadowIdx1 = int(uLights.shadowMeta[1].z + 0.5);
			float shadowStr = uLights.pbrParams.w;

			vec3 specAccum = vec3(0.0);
			float reliefNum = 0.0;
			float reliefDen = 0.0;
			float shadowNum = 0.0;
			float shadowDen = 0.0;

			for(int i = 0; i < 16; i++) {
				if(i >= lightCount) {
					break;
				}
				vec3 toLight = uLights.lights[i].posRadius.xyz - W;
				float radius = max(uLights.lights[i].posRadius.w, 1.0);
				float dist2 = dot(toLight, toLight);
				if(dist2 >= radius * radius || dist2 < 1e-4) {
					continue;
				}
				float dist = sqrt(dist2);
				vec3 L = toLight / dist;

				float att = clamp(1.0 - dist / radius, 0.0, 1.0);
				att = att * att;

				float NgdotL = dot(Ng, L);
				float NdotL = max(dot(N, L), 0.0);
				if(NgdotL <= -0.15) {
					continue;
				}

				float vis = 1.0;
				if(shadowStr > 0.01 && NgdotL > 0.02) {
					if(i == shadowIdx0) {
						vis = sampleShadowAtlasPCF(0, W, Ng);
					} else if(i == shadowIdx1) {
						vis = sampleShadowAtlasPCF(1, W, Ng);
					}
				}

				vec3 lightCol = uLights.lights[i].colorInt.rgb * uLights.lights[i].colorInt.w;
				float lightW = att * max(dot(lightCol, vec3(0.2126, 0.7152, 0.0722)), 0.05);

				// Accumulate weighted dynamic shadow visibility across lights contributing to this pixel
				shadowNum += vis * lightW;
				shadowDen += lightW;

				// Normal-map directional relief relative to geometric triangle normal
				float ratio = clamp(NdotL / max(NgdotL, 0.22), 0.30, 1.65);
				reliefNum += ratio * lightW;
				reliefDen += lightW;

				// Cook-Torrance GGX specular reflection (clamped softly to prevent harsh white pixel spikes)
				if(NdotL > 0.0 && vis > 0.001) {
					vec3 spec = min(evalGGXSpecular(N, V, L, F0, roughness), vec3(0.95));
					specAccum += spec * lightCol * (att * NdotL * vis);
				}
			}

			lin *= matAo;

			if(reliefDen > 1e-4) {
				float avgRelief = reliefNum / reliefDen;
				float reliefBlend = hasNormalMap ? 0.85 : 0.42;
				lin *= mix(1.0, avgRelief, reliefBlend);
			}

			// Carve soft, physically-weighted cast shadows from iron bars, pillars, arches & characters
			if(shadowDen > 1e-4 && shadowStr > 0.01) {
				float avgVis = shadowNum / shadowDen;
				// Subtle direct-light lift on lit side (+10%), deep readable shadow on occluded side
				float shadowFactor = mix(1.0 - shadowStr, 1.08, avgVis);
				lin *= shadowFactor;
			}

			lin *= (1.0 - metallic * 0.35);
			float surfaceSpecScale = (surfaceKind == 2u) ? 0.0
			                       : ((surfaceKind == 1u) ? 0.95
			                       : ((surfaceKind == 4u || hasOrmMap) ? 0.70
			                       : ((surfaceKind == 3u) ? 0.45 : 0.25)));
			float specMul = uLights.pbrParams.y * surfaceSpecScale;
			lin += specAccum * (illumGate * specMul);

			// Surface-specific shader finishing: Water Fresnel reflection + caustics / Lava HDR magma glow
			if(surfaceKind == 1u && uLights.envTime.y > 0.5) {
				float NdotV = clamp(dot(N, V), 0.0, 1.0);
				float fresnel = 0.04 + 0.96 * pow(1.0 - NdotV, 4.2);
				vec3 deepWaterTint = vec3(0.58, 0.86, 0.92);
				vec3 envReflect = mix(vec3(0.03, 0.06, 0.075), vec3(0.11, 0.09, 0.07), clamp(N.x * 0.5 + 0.5, 0.0, 1.0));
				float crest = pow(clamp(1.0 - abs(dot(N, Ng)) * 0.994, 0.0, 1.0) * 16.0, 1.8);
				lin = lin * mix(deepWaterTint, vec3(1.0), 0.55) + envReflect * (fresnel * 0.72) + vec3(0.025, 0.045, 0.055) * (crest * illumGate);
			} else if(surfaceKind == 2u && uLights.envTime.z > 0.5) {
				// Rich volcanic HDR magma (deep crimson -> fiery orange-amber, zero white specular)
				float flow = evalLavaFlow(W, t);
				float heat = clamp(albedoLum * 1.25 + (albedoSrgb.r - albedoSrgb.b) * 0.40, 0.0, 1.0);
				float moltenMask = smoothstep(0.26, 0.78, heat * (0.82 + 0.32 * flow));
				vec3 crustCol = lin * 0.55;
				vec3 magmaCore = mix(vec3(0.72, 0.09, 0.008), vec3(1.35, 0.28, 0.02), smoothstep(0.35, 0.95, moltenMask * (0.85 + 0.25 * flow)));
				lin = mix(crustCol, magmaCore, moltenMask);
			}
		}
	}

	// Apply fog in linear HDR space so torches and distant tunnels blend smoothly
	if(u.fogColor.a > 0.5) {
		float denom = max(u.fogParams.y - u.fogParams.x, 1e-4);
		float factor = clamp((u.fogParams.y - v_fogDepth) / denom, 0.0, 1.0);
		vec3 fogLin = srgbToLinear(clamp(u.fogColor.rgb, 0.0, 1.0));
		lin = mix(fogLin, lin, factor);
	}

	out_color = vec4(lin, res.a);
}
