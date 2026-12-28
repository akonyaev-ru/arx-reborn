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
	vec4 pbrParams;         // x = enablePbr (1 or 0), y = specStrength, z = reliefStrength, w = unused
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

void main() {
	vec4 res = v_color;
	vec3 albedoSrgb = vec3(1.0);
	bool hasTex0 = (u.stageColorOps.x != 0u || u.stageAlphaOps.x != 0u);
	uint flagsMask = u.stageColorOps.w;

	if(hasTex0) {
		vec4 t0 = texture(u_tex0, v_uv0);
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
		// Physically-based GPU normal relief + Cook-Torrance GGX specular from active scene lights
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

			vec3 N = Ng;
			if(hasNormalMap) {
				vec3 nTan = texture(u_normalMap, v_uv0).xyz * 2.0 - 1.0;
				nTan.xy *= uLights.pbrParams.z;
				nTan = normalize(nTan);
				mat3 TBN = cotangentFrame(Ng, W, v_uv0);
				N = normalize(TBN * nTan);
			} else {
				// Subtle procedural micro-relief from albedo gradients for legacy textures without normal maps
				float h = dot(albedoSrgb, vec3(0.299, 0.587, 0.114));
				float dHx = dFdx(h);
				float dHy = dFdy(h);
				vec3 r1 = cross(dpy, Ng);
				vec3 r2 = cross(Ng, dpx);
				float det = dot(dpx, r1);
				if(abs(det) > 1e-7) {
					vec3 surfGrad = sign(det) * (dHx * r1 + dHy * r2) / max(abs(det), 1e-4);
					N = normalize(Ng - surfGrad * 0.65);
				}
			}

			float matAo = 1.0;
			float roughness = 0.72;
			float metallic = 0.0;
			if(hasOrmMap) {
				vec3 orm = texture(u_ormMap, v_uv0).rgb;
				matAo = mix(1.0, orm.r, 0.75);
				roughness = clamp(orm.g, 0.08, 0.96);
				metallic = clamp(orm.b, 0.0, 1.0);
			} else {
				// Natural roughness variation: darker crevices / damp stone slightly glossier
				roughness = clamp(mix(0.56, 0.84, smoothstep(0.05, 0.55, albedoLum)), 0.12, 0.95);
			}

			vec3 F0 = mix(vec3(0.04), albedoLin, metallic);
			float baseLum = dot(lin, vec3(0.2126, 0.7152, 0.0722));
			// Gate PBR specular by Arx's pre-occluded illumination so lights never bleed through solid walls
			float illumGate = smoothstep(0.008, 0.09, baseLum);

			int lightCount = int(uLights.cameraPosAndCount.w + 0.5);
			vec3 specAccum = vec3(0.0);
			float reliefNum = 0.0;
			float reliefDen = 0.0;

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

				vec3 lightCol = uLights.lights[i].colorInt.rgb * uLights.lights[i].colorInt.w;
				float lightW = att * max(dot(lightCol, vec3(0.2126, 0.7152, 0.0722)), 0.05);

				// Normal-map directional relief relative to geometric triangle normal
				float ratio = clamp(NdotL / max(NgdotL, 0.22), 0.30, 1.65);
				reliefNum += ratio * lightW;
				reliefDen += lightW;

				// Cook-Torrance GGX specular reflection (torch glints on wet stone & forged metal)
				if(NdotL > 0.0) {
					vec3 spec = evalGGXSpecular(N, V, L, F0, roughness);
					specAccum += spec * lightCol * (att * NdotL);
				}
			}

			// Apply material ambient occlusion from Blender ORM map
			lin *= matAo;

			// Apply directional normal-map relief modulation
			if(reliefDen > 1e-4) {
				float avgRelief = reliefNum / reliefDen;
				float reliefBlend = hasNormalMap ? 0.85 : 0.42;
				lin *= mix(1.0, avgRelief, reliefBlend);
			}

			// Metallic surfaces darken diffuse slightly and boost specular
			lin *= (1.0 - metallic * 0.45);
			float specMul = uLights.pbrParams.y * (hasOrmMap ? 1.35 : 0.75);
			lin += specAccum * (illumGate * specMul);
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
