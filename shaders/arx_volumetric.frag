#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_depthTex;
layout(set = 2, binding = 1) uniform sampler2D u_shadowAtlas;

struct GpuLight {
	vec4 posRadius; // xyz = world pos, w = falloff end radius
	vec4 colorInt;  // rgb = linear light color, w = intensity
	vec4 meta;      // x = fallstart, y = isDynamic, z = isVolumetric, w = shadowSlot (-1 or 0..3)
};

layout(set = 3, binding = 0) uniform VolumetricUniforms {
	mat4 invViewProj;
	vec4 cameraPosAndCount; // xyz = camera world pos, w = active light count (0..32)
	vec4 volParams;         // x = scatterStrength, y = fogDensity, z = gPhase, w = maxDist
	vec4 shadowPosNear[4];  // xyz = shadow light world pos, w = near plane
	vec4 shadowFarEn[4];    // x = far plane, y = enabled (0/1), z = lightIndex, w = unused
	vec4 screenAndAmbient;  // xy = halfRes size, z = unused, w = levelFogStrength
	vec4 levelFogColor;     // rgb = linear level fog color, w = unused
	GpuLight lights[32];
} u;

layout(location = 0) out vec4 out_vol;

const float PI = 3.14159265359;

float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

vec3 reconstructWorldPos(vec2 uv, float depth) {
	vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	vec4 clip = vec4(ndc, depth, 1.0);
	vec4 wp = u.invViewProj * clip;
	return wp.xyz / max(wp.w, 1e-5);
}

float hgPhase(float cosTheta, float g) {
	float g2 = g * g;
	float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 0.05);
	return (1.0 - g2) / (4.0 * PI * pow(denom, 1.5));
}

// Single-tap lookup in 6x4 shadow atlas (3072x2048: 6 faces x 4 shadow lights)
float sampleShadowPoint(int slot, vec3 worldPos) {
	if(slot < 0 || slot >= 4 || u.shadowFarEn[slot].y < 0.5) {
		return 1.0;
	}
	vec3 lightPos = u.shadowPosNear[slot].xyz;
	float zNear = u.shadowPosNear[slot].w;
	float zFar = u.shadowFarEn[slot].x;
	vec3 v = worldPos - lightPos;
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

	localUV = clamp(localUV, vec2(0.002), vec2(0.998));
	vec2 atlasUV = vec2((faceIdx + localUV.x) / 6.0, (float(slot) + localUV.y) / 4.0);
	float storedDepth = texture(u_shadowAtlas, atlasUV).r;
	float expectedDepth = (zFar / max(zFar - zNear, 1.0)) * (1.0 - zNear / major);
	return (expectedDepth - 0.0025 <= storedDepth) ? 1.0 : 0.0;
}

void main() {
	float depth = texture(u_depthTex, v_uv).r;
	if(depth <= 1e-6) {
		out_vol = vec4(0.0);
		return;
	}

	vec3 camPos = u.cameraPosAndCount.xyz;
	vec3 endPos = (depth >= 0.99995)
	              ? (camPos + normalize(reconstructWorldPos(v_uv, 0.999) - camPos) * u.volParams.w)
	              : reconstructWorldPos(v_uv, depth);

	vec3 ray = endPos - camPos;
	float totalDist = length(ray);
	float marchDist = min(totalDist, u.volParams.w);
	if(marchDist < 16.0) {
		out_vol = vec4(0.0);
		return;
	}

	vec3 rayDir = ray / max(totalDist, 1e-4);
	int lightCount = int(u.cameraPosAndCount.w + 0.5);

	const int STEPS = 12;
	float stepLen = marchDist / float(STEPS);
	vec2 px = v_uv * u.screenAndAmbient.xy;
	float jitter = ign(px);

	vec3 accum = vec3(0.0);
	float g = u.volParams.z;

	for(int s = 0; s < STEPS; s++) {
		float t = (float(s) + jitter) * stepLen;
		vec3 P = camPos + rayDir * t;

		float nearFade = smoothstep(25.0, 160.0, t);
		float density = u.volParams.y * nearFade;
		if(density <= 1e-7) {
			continue;
		}

		float visSlot[4];
		visSlot[0] = (u.shadowFarEn[0].y > 0.5) ? sampleShadowPoint(0, P) : 1.0;
		visSlot[1] = (u.shadowFarEn[1].y > 0.5) ? sampleShadowPoint(1, P) : 1.0;
		visSlot[2] = (u.shadowFarEn[2].y > 0.5) ? sampleShadowPoint(2, P) : 1.0;
		visSlot[3] = (u.shadowFarEn[3].y > 0.5) ? sampleShadowPoint(3, P) : 1.0;

		vec3 stepLight = vec3(0.0);
		for(int i = 0; i < 32; i++) {
			if(i >= lightCount) {
				break;
			}
			// Only scatter volumetric air around shadow-mapped real fire/torches so fog can NEVER bleed through solid walls/ridges!
			if(u.lights[i].meta.z < 0.5) {
				continue;
			}
			int slot = (u.lights[i].meta.w >= -0.2) ? int(u.lights[i].meta.w + 0.5) : -1;
			if(slot < 0 || slot >= 4) {
				continue;
			}

			vec3 toL = u.lights[i].posRadius.xyz - P;
			float radius = max(u.lights[i].posRadius.w, 1.0);
			float d2 = dot(toL, toL);
			if(d2 >= radius * radius || d2 < 9.0) {
				continue;
			}
			float d = sqrt(d2);
			vec3 L = toL / d;

			float coreFade = smoothstep(18.0, 75.0, d);
			float att = clamp(1.0 - d / radius, 0.0, 1.0);
			att = (att * att * coreFade) / (2.2 + d2 * 0.000028);

			float vis = visSlot[slot];
			float cosTheta = dot(rayDir, L);
			float phase = mix(1.0 / (4.0 * PI), hgPhase(cosTheta, g), 0.48);
			vec3 contrib = u.lights[i].colorInt.rgb * (u.lights[i].colorInt.w * att * phase * vis);
			stepLight += min(contrib, vec3(0.09));
		}

		// Zero artificial grey-blue milk in pitch-black dungeons; use only real level fog color if active
		vec3 ambientAir = u.levelFogColor.rgb * (u.screenAndAmbient.w * smoothstep(300.0, 1050.0, t));
		accum += (stepLight * u.volParams.x + ambientAir) * (density * stepLen);
	}

	accum = accum / (1.0 + accum * 0.5);
	out_vol = vec4(min(accum, vec3(0.75)), 1.0);
}
