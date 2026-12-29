#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_depthTex;

layout(set = 3, binding = 0) uniform GtaoUniforms {
	mat4 invProj;
	vec4 texelAndParams; // xy = 1/aoSize, z = worldRadius (~45.0), w = intensity (~1.35)
	vec4 projParams;     // x = proj[0][0], y = -proj[1][1], z = bias (~1.5), w = maxScreenRadius (~48.0 px)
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
	out_ao = vec4(ao, ao, ao, 1.0);
}
