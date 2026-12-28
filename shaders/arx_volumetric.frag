#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_depthTex;
layout(set = 2, binding = 1) uniform sampler2D u_shadowAtlas;

struct GpuLight {
	vec4 posRadius; // xyz = world pos, w = falloff end radius
	vec4 colorInt;  // rgb = linear light color, w = intensity
};

layout(set = 3, binding = 0) uniform VolumetricUniforms {
	mat4 invViewProj;
	vec4 cameraPosAndCount; // xyz = camera world pos, w = active light count (0..16)
	vec4 volParams;         // x = scatterStrength, y = fogDensity, z = gPhase (Henyey-Greenstein), w = maxDist
	vec4 shadowPosNear[2];  // xyz = shadow light world pos, w = near plane
	vec4 shadowMeta[2];     // x = far plane, y = enabled (0/1), z = lightIndex (-1 if none), w = unused
	vec4 screenAndBias;     // xy = halfRes size, z = shadowBias, w = ambientFogStrength
	GpuLight lights[16];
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

// Henyey-Greenstein phase function for forward-scattered firelight halos & god-rays
float hgPhase(float cosTheta, float g) {
	float g2 = g * g;
	float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 0.05);
	return (1.0 - g2) / (4.0 * PI * pow(denom, 1.5));
}

// Single-tap shadow visibility in 6-face 2D atlas (3x4 tiles of 512x512, 2 lights stacked vertically)
float sampleShadowPoint(int slot, vec3 worldPos) {
	if(u.shadowMeta[slot].y < 0.5) {
		return 1.0;
	}
	vec3 lightPos = u.shadowPosNear[slot].xyz;
	float zNear = u.shadowPosNear[slot].w;
	float zFar = u.shadowMeta[slot].x;
	vec3 v = worldPos - lightPos;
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

	localUV = clamp(localUV, vec2(0.002), vec2(0.998));
	vec2 atlasUV = vec2((col + localUV.x) / 3.0, (float(slot) * 2.0 + row + localUV.y) / 4.0);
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
	if(marchDist < 12.0) {
		out_vol = vec4(0.0);
		return;
	}

	vec3 rayDir = ray / max(totalDist, 1e-4);
	int lightCount = int(u.cameraPosAndCount.w + 0.5);
	int shadowIdx0 = int(u.shadowMeta[0].z + 0.5);
	int shadowIdx1 = int(u.shadowMeta[1].z + 0.5);

	const int STEPS = 14;
	float stepLen = marchDist / float(STEPS);
	vec2 px = v_uv * u.screenAndBias.xy;
	float jitter = ign(px);

	vec3 accum = vec3(0.0);
	float g = u.volParams.z;

	for(int s = 0; s < STEPS; s++) {
		float t = (float(s) + jitter) * stepLen;
		vec3 P = camPos + rayDir * t;

		// Subtle distance-weighted subterranean mist density (thicker further down tunnels, clean right near camera)
		float nearFade = smoothstep(20.0, 140.0, t);
		float density = u.volParams.y * nearFade;
		if(density <= 1e-6) {
			continue;
		}

		// Shadow visibility for the 2 hero shadow-casting torches (creates real god-rays through bars & doorways!)
		float vis0 = (u.shadowMeta[0].y > 0.5) ? sampleShadowPoint(0, P) : 1.0;
		float vis1 = (u.shadowMeta[1].y > 0.5) ? sampleShadowPoint(1, P) : 1.0;

		vec3 stepLight = vec3(0.0);
		for(int i = 0; i < 16; i++) {
			if(i >= lightCount) {
				break;
			}
			vec3 toL = u.lights[i].posRadius.xyz - P;
			float radius = max(u.lights[i].posRadius.w, 1.0);
			float d2 = dot(toL, toL);
			if(d2 >= radius * radius || d2 < 4.0) {
				continue;
			}
			float d = sqrt(d2);
			vec3 L = toL / d;

			// Smooth near-core fade so invisible mid-air ambient cave lights never form floating glowing orbs
			float coreFade = smoothstep(24.0, 110.0, d);
			float att = clamp(1.0 - d / radius, 0.0, 1.0);
			att = (att * att * coreFade) / (1.8 + d2 * 0.000018);

			float vis = 1.0;
			if(i == shadowIdx0) {
				vis = vis0;
			} else if(i == shadowIdx1) {
				vis = vis1;
			}

			// Restrained Henyey-Greenstein + isotropic dungeon dust mix
			float cosTheta = dot(rayDir, L);
			float phase = mix(1.0 / (4.0 * PI), hgPhase(cosTheta, g), 0.45);
			vec3 contrib = u.lights[i].colorInt.rgb * (u.lights[i].colorInt.w * att * phase * vis);
			stepLight += min(contrib, vec3(0.10));
		}

		// Gentle cool subterranean ambient air scatter in distant corridors
		vec3 ambientAir = vec3(0.018, 0.024, 0.036) * u.screenAndBias.w * smoothstep(220.0, 950.0, t);
		accum += (stepLight * u.volParams.x + ambientAir) * (density * stepLen);
	}

	// Soft clamp to prevent over-bright whiteout when standing directly inside a torch
	accum = accum / (1.0 + accum * 0.45);
	out_vol = vec4(min(accum, vec3(1.2)), 1.0);
}
