#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_srcTex;

layout(set = 3, binding = 0) uniform BloomBlurUniforms {
	vec4 stepDir; // xy = texel step direction (scaled by spread), zw = unused
} u;

layout(location = 0) out vec4 out_color;

void main() {
	const float weights[5] = float[5](0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216);
	vec3 sum = texture(u_srcTex, v_uv).rgb * weights[0];
	for(int i = 1; i <= 4; i++) {
		vec2 off = u.stepDir.xy * float(i);
		sum += texture(u_srcTex, clamp(v_uv + off, vec2(0.001), vec2(0.999))).rgb * weights[i];
		sum += texture(u_srcTex, clamp(v_uv - off, vec2(0.001), vec2(0.999))).rgb * weights[i];
	}
	out_color = vec4(sum, 1.0);
}
