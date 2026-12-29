#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_srcTex;

layout(set = 3, binding = 0) uniform BloomBlurUniforms {
	vec4 stepDir; // xy = texel step direction (scaled by spread), zw = unused
} u;

layout(location = 0) out vec4 out_color;

void main() {
	// 5-tap hardware bilinear Gaussian blur (exact match to 9-tap discrete Pascal/Gaussian kernel)
	vec2 stepUV = u.stepDir.xy;
	vec3 sum = texture(u_srcTex, v_uv).rgb * 0.22702703;
	vec2 off1 = stepUV * 1.38461538;
	vec2 off2 = stepUV * 3.23076923;
	sum += texture(u_srcTex, clamp(v_uv + off1, vec2(0.001), vec2(0.999))).rgb * 0.31621622;
	sum += texture(u_srcTex, clamp(v_uv - off1, vec2(0.001), vec2(0.999))).rgb * 0.31621622;
	sum += texture(u_srcTex, clamp(v_uv + off2, vec2(0.001), vec2(0.999))).rgb * 0.07027027;
	sum += texture(u_srcTex, clamp(v_uv - off2, vec2(0.001), vec2(0.999))).rgb * 0.07027027;
	out_color = vec4(sum, 1.0);
}
