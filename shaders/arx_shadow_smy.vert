#version 450

layout(location = 0) in vec3 in_pos;

layout(set = 1, binding = 0) uniform ShadowVsUniforms {
	mat4 lightViewProj;
	mat4 invCameraViewProj;
	vec4 viewportScale;
} u;

void main() {
	gl_Position = u.lightViewProj * vec4(in_pos, 1.0);
}
