#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_depthTex;

layout(set = 3, binding = 0) uniform GtaoUniforms {
	mat4 invProj;
	mat4 proj;
	vec4 texelAndParams;    // xy = 1/aoSize, z = worldRadius (~52.0), w = intensity (~0.95)
	vec4 projParams;        // x = proj[0][0], y = -proj[1][1], z = bias (~1.5), w = maxScreenRadius (~52.0 px)
	vec4 contactLightView;  // xyz = dominant light pos in view space, w = light radius (>0 enables contact shadows)
	vec4 contactParams;     // x = rayWorldLen (~24), y = maxThickness (~14), z = strength (~0.48), w = steps (8..10)
} u;

layout(location = 0) out vec4 out_ao;

vec3 reconstructViewPos(vec2 uv, float depth) {
	vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	float invW = 1.0 / max(u.invProj[2].w * depth + u.invProj[3].w, 1e-5);
	float vz = (u.invProj[2].z * depth + u.invProj[3].z) * invW;
	vec2 vxy = (vec2(u.invProj[0].x, u.invProj[1].y) * ndc + u.invProj[3].xy) * invW;
	return vec3(vxy, vz);
}

// Interleaved Gradient Noise (Jimenez 2014)
float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

void main() {
	float centerDepth = texture(u_depthTex, v_uv).r;
	if(centerDepth >= 0.99995 || centerDepth <= 1e-6) {
		out_ao = vec4(1.0);
		return;
	}

	vec3 P = reconstructViewPos(v_uv, centerDepth);
	float viewZ = abs(P.z);
	if(viewZ < 2.0 || viewZ > 3500.0) {
		out_ao = vec4(1.0);
		return;
	}

	// Reconstruct smooth view-space normal using minimum-depth-difference neighbors
	// to avoid black outlines along foreground/background silhouettes.
	vec2 tx = u.texelAndParams.xy;
	float dL = texture(u_depthTex, v_uv - vec2(tx.x, 0.0)).r;
	float dR = texture(u_depthTex, v_uv + vec2(tx.x, 0.0)).r;
	float dU = texture(u_depthTex, v_uv - vec2(0.0, tx.y)).r;
	float dD = texture(u_depthTex, v_uv + vec2(0.0, tx.y)).r;

	vec3 pL = reconstructViewPos(v_uv - vec2(tx.x, 0.0), dL);
	vec3 pR = reconstructViewPos(v_uv + vec2(tx.x, 0.0), dR);
	vec3 pU = reconstructViewPos(v_uv - vec2(0.0, tx.y), dU);
	vec3 pD = reconstructViewPos(v_uv + vec2(0.0, tx.y), dD);

	vec3 dPdx = (abs(pR.z - P.z) < abs(P.z - pL.z)) ? (pR - P) : (P - pL);
	vec3 dPdy = (abs(pD.z - P.z) < abs(P.z - pU.z)) ? (pD - P) : (P - pU);
	vec3 N = normalize(cross(dPdy, dPdx));
	// Ensure normal faces the camera (origin in view space)
	if(dot(N, -P) < 0.0) {
		N = -N;
	}

	float worldRadius = u.texelAndParams.z;
	float screenRadiusPx = clamp((worldRadius / viewZ) * u.projParams.y * (0.5 / tx.y), 3.0, u.projParams.w);
	vec2 screenRadiusUV = vec2(screenRadiusPx) * tx;

	vec2 pixelCoord = v_uv / tx;
	float noiseAngle = ign(pixelCoord) * 6.2831853;
	float noiseStep = fract(ign(pixelCoord + vec2(17.0, 31.0)));

	const int NUM_DIRS = 4;
	const int NUM_STEPS = 2;
	float bias = u.projParams.z;
	float invR2 = 1.0 / (worldRadius * worldRadius);
	float occ = 0.0;

	for(int d = 0; d < NUM_DIRS; d++) {
		float angle = noiseAngle + float(d) * (6.2831853 / float(NUM_DIRS));
		vec2 dir = vec2(cos(angle), sin(angle));
		float maxH = 0.0;

		for(int s = 1; s <= NUM_STEPS; s++) {
			float frac = (float(s) - 0.5 + 0.5 * noiseStep) / float(NUM_STEPS);
			vec2 sampleUV = clamp(v_uv + dir * screenRadiusUV * frac, tx, vec2(1.0) - tx);
			float sDepth = texture(u_depthTex, sampleUV).r;
			if(sDepth >= 0.99995 || sDepth <= 1e-6) {
				continue;
			}
			vec3 S = reconstructViewPos(sampleUV, sDepth);
			vec3 V = S - P;
			float dist2 = dot(V, V);
			if(dist2 < 1e-4 || dist2 > worldRadius * worldRadius * 2.25) {
				continue;
			}
			float invDist = inversesqrt(dist2);
			float ndotv = dot(N, V * invDist);
			float horizon = max(0.0, ndotv - bias * invDist);
			float falloff = clamp(1.0 - dist2 * invR2 * 0.55, 0.0, 1.0);
			maxH = max(maxH, horizon * falloff);
		}
		occ += maxH;
	}

	occ = (occ / float(NUM_DIRS)) * u.texelAndParams.w;
	float ao = clamp(1.0 - occ, 0.15, 1.0);

	// Screen-Space Contact Shadows toward the nearest dominant dungeon light (grounds boots, props, barrels & steps)
	float contactShadow = 0.0;
	if(u.contactLightView.w > 1.0 && u.contactParams.z > 0.01 && viewZ < 1400.0) {
		vec3 toL = u.contactLightView.xyz - P;
		float lightDist = length(toL);
		if(lightDist > 2.0 && lightDist < u.contactLightView.w) {
			vec3 L = toL / lightDist;
			float ndotl = dot(N, L);
			if(ndotl > 0.08) {
				int steps = int(clamp(u.contactParams.w, 4.0, 12.0));
				float rayLen = min(u.contactParams.x, lightDist * 0.65);
				float maxThick = u.contactParams.y;
				float jitter = fract(ign(pixelCoord + vec2(43.0, 19.0)));
				// Start slightly offset along surface normal + light dir to prevent self-shadowing on flat walls
				vec3 rayStart = P + N * 0.55 + L * 0.65;
				float hit = 0.0;
				for(int s = 1; s <= 12; s++) {
					if(s > steps) {
						break;
					}
					float t = (float(s) - 0.5 + 0.5 * jitter) / float(steps);
					vec3 sampleP = rayStart + L * (rayLen * t);
					vec4 clip = u.proj * vec4(sampleP, 1.0);
					if(abs(clip.w) < 1e-4) {
						continue;
					}
					vec2 sUV = vec2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
					if(sUV.x <= tx.x || sUV.x >= 1.0 - tx.x || sUV.y <= tx.y || sUV.y >= 1.0 - tx.y) {
						break;
					}
					float sDepth = texture(u_depthTex, sUV).r;
					if(sDepth >= 0.99995 || sDepth <= 1e-6) {
						continue;
					}
					vec3 occP = reconstructViewPos(sUV, sDepth);
					float deltaZ = abs(sampleP.z) - abs(occP.z);
					if(deltaZ > 0.55 && deltaZ < maxThick) {
						float thickFade = 1.0 - smoothstep(maxThick * 0.55, maxThick, deltaZ);
						float distFade = 1.0 - smoothstep(0.65, 1.0, t);
						hit = max(hit, thickFade * distFade);
					}
				}
				float lightAtt = 1.0 - smoothstep(u.contactLightView.w * 0.55, u.contactLightView.w, lightDist);
				float viewFade = 1.0 - smoothstep(900.0, 1400.0, viewZ);
				float edgeFade = min(min(v_uv.x, 1.0 - v_uv.x), min(v_uv.y, 1.0 - v_uv.y));
				edgeFade = smoothstep(0.0, 0.04, edgeFade);
				contactShadow = hit * lightAtt * viewFade * edgeFade * smoothstep(0.08, 0.25, ndotl);
			}
		}
	}

	float finalAo = clamp(ao * mix(1.0, 1.0 - contactShadow, u.contactParams.z), 0.14, 1.0);
	out_ao = vec4(finalAo, finalAo, finalAo, 1.0);
}
