#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_hdrTex;

layout(set = 3, binding = 0) uniform PrefilterUniforms {
	vec4 texelAndThreshold; // xy = 1/srcSize, z = threshold (~0.85), w = knee (~0.45)
} u;

layout(location = 0) out vec4 out_bloom;

float luma(vec3 c) {
	return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 softThreshold(vec3 c, float threshold, float knee) {
	float br = max(max(c.r, c.g), c.b);
	float rq = clamp(br - threshold + knee, 0.0, 2.0 * knee);
	rq = (rq * rq) / (4.0 * knee + 1e-5);
	float weight = max(rq, br - threshold) / max(br, 1e-5);
	return c * weight;
}

void main() {
	// 4-tap Karis-averaged box filter to prevent firefly shimmering on high-contrast pixels
	vec2 tx = u.texelAndThreshold.xy;
	vec3 c0 = max(texture(u_hdrTex, v_uv + vec2(-0.5, -0.5) * tx).rgb, vec3(0.0));
	vec3 c1 = max(texture(u_hdrTex, v_uv + vec2( 0.5, -0.5) * tx).rgb, vec3(0.0));
	vec3 c2 = max(texture(u_hdrTex, v_uv + vec2(-0.5,  0.5) * tx).rgb, vec3(0.0));
	vec3 c3 = max(texture(u_hdrTex, v_uv + vec2( 0.5,  0.5) * tx).rgb, vec3(0.0));

	float w0 = 1.0 / (1.0 + luma(c0));
	float w1 = 1.0 / (1.0 + luma(c1));
	float w2 = 1.0 / (1.0 + luma(c2));
	float w3 = 1.0 / (1.0 + luma(c3));

	vec3 avg = (c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3) / max(w0 + w1 + w2 + w3, 1e-5);
	vec3 bright = softThreshold(avg, u.texelAndThreshold.z, u.texelAndThreshold.w);
	out_bloom = vec4(min(bright, vec3(6.0)), 1.0);
}
