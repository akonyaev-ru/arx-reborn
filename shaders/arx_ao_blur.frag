#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_aoTex;
layout(set = 2, binding = 1) uniform sampler2D u_depthTex;

layout(set = 3, binding = 0) uniform BlurUniforms {
	vec4 dirAndSharpness; // xy = texel step direction (e.g. (1/w,0) or (0,1/h)), z = depthSharpness, w = unused
} u;

layout(location = 0) out vec4 out_ao;

void main() {
	float centerAO = texture(u_aoTex, v_uv).r;
	float centerDepth = texture(u_depthTex, v_uv).r;
	if(centerDepth >= 0.99995) {
		out_ao = vec4(1.0);
		return;
	}

	const float weights[3] = float[3](0.38774, 0.24477, 0.06136);
	float sum = centerAO * weights[0];
	float wSum = weights[0];
	float sharpness = u.dirAndSharpness.z;

	for(int i = 1; i <= 2; i++) {
		vec2 off = u.dirAndSharpness.xy * (float(i) * 1.45);

		vec2 uvP = clamp(v_uv + off, vec2(0.001), vec2(0.999));
		float dP = texture(u_depthTex, uvP).r;
		float wP = weights[i] / (1.0 + abs(dP - centerDepth) * sharpness * 2.2);
		sum += texture(u_aoTex, uvP).r * wP;
		wSum += wP;

		vec2 uvN = clamp(v_uv - off, vec2(0.001), vec2(0.999));
		float dN = texture(u_depthTex, uvN).r;
		float wN = weights[i] / (1.0 + abs(dN - centerDepth) * sharpness * 2.2);
		sum += texture(u_aoTex, uvN).r * wN;
		wSum += wN;
	}

	float ao = sum / max(wSum, 1e-4);
	out_ao = vec4(ao, ao, ao, 1.0);
}
