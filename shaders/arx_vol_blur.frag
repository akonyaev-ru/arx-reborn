#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_volTex;
layout(set = 2, binding = 1) uniform sampler2D u_depthTex;

layout(set = 3, binding = 0) uniform VolBlurUniforms {
	vec4 dirAndSharpness; // xy = texelStep, z = depthSharpness, w = unused
} u;

layout(location = 0) out vec4 out_vol;

void main() {
	float centerDepth = texture(u_depthTex, v_uv).r;
	vec3 centerVal = texture(u_volTex, v_uv).rgb;

	const float weights[5] = float[5](0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216);
	vec3 sum = centerVal * weights[0];
	float wSum = weights[0];

	vec2 stepUV = u.dirAndSharpness.xy;
	float sharp = u.dirAndSharpness.z;

	for(int i = 1; i < 5; i++) {
		vec2 off = stepUV * float(i) * 1.35;

		vec2 uvP = clamp(v_uv + off, vec2(0.0), vec2(1.0));
		float dP = texture(u_depthTex, uvP).r;
		float wP = weights[i] * exp(-abs(dP - centerDepth) * sharp);
		sum += texture(u_volTex, uvP).rgb * wP;
		wSum += wP;

		vec2 uvN = clamp(v_uv - off, vec2(0.0), vec2(1.0));
		float dN = texture(u_depthTex, uvN).r;
		float wN = weights[i] * exp(-abs(dN - centerDepth) * sharp);
		sum += texture(u_volTex, uvN).rgb * wN;
		wSum += wN;
	}

	out_vol = vec4(sum / max(wSum, 1e-4), 1.0);
}
