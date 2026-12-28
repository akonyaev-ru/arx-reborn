#version 450

layout(location = 0) in vec2 v_uv0;

layout(set = 2, binding = 0) uniform sampler2D u_tex0;

layout(set = 3, binding = 0) uniform ShadowFsUniforms {
	vec4 params; // x = alphaThreshold (< 0 disabled, >= 0 alpha cutout for grates/bars/chains)
} u;

void main() {
	if(u.params.x >= 0.0) {
		float a = texture(u_tex0, v_uv0).a;
		if(a <= u.params.x) {
			discard;
		}
	}
}
