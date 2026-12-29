#version 450

layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_hdrTex;
layout(set = 2, binding = 1) uniform sampler2D u_aoTex;
layout(set = 2, binding = 2) uniform sampler2D u_bloomNearTex;
layout(set = 2, binding = 3) uniform sampler2D u_bloomWideTex;
layout(set = 2, binding = 4) uniform sampler2D u_volTex;

layout(set = 3, binding = 0) uniform TonemapUniforms {
	vec4 params;      // x = exposure, y = bloomStrength, z = aoStrength, w = gamma
	vec4 screenSize;  // xy = targetWidth, targetHeight, z = enablePostProcess (>1.5 enables CAS upscale sharpening), w = volStrength
} u;

layout(location = 0) out vec4 out_color;

// Khronos PBR Neutral Tone Mapper (zero-toe variant to preserve subterranean shadow detail)
vec3 pbrNeutralToneMapping(vec3 color) {
	const float startCompression = 0.74;
	const float d = 1.0 - startCompression;
	const float desaturation = 0.18;

	float peak = max(color.r, max(color.g, color.b));
	if(peak < startCompression) {
		return color;
	}
	float newPeak = 1.0 - d * d / (peak + d - startCompression);
	color *= newPeak / max(peak, 1e-5);

	float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
	return mix(color, vec3(newPeak), g);
}

// Stephen Hill ACES Fitted (RRT + ODT in AP1 color space for natural highlight roll-off)
vec3 acesFitted(vec3 color) {
	const mat3 ACESInputMat = mat3(
		0.59719, 0.07600, 0.02840,
		0.35458, 0.90834, 0.13383,
		0.04823, 0.01566, 0.83777
	);
	const mat3 ACESOutputMat = mat3(
		 1.60475, -0.10208, -0.00327,
		-0.53108,  1.10813, -0.07276,
		-0.07367, -0.00605,  1.07602
	);
	vec3 v = ACESInputMat * color;
	vec3 a = v * (v + 0.0245786) - 0.000090537;
	vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
	return clamp(ACESOutputMat * (a / b), 0.0, 1.0);
}

vec3 linearToSrgb(vec3 c) {
	vec3 lo = c * 12.92;
	vec3 hi = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
	return mix(lo, hi, step(vec3(0.0031308), c));
}

float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// 5-tap Reinhard-bounded Contrast-Adaptive Sharpening (CAS) for sub-native 3D Render Scale -> Retina upscale
vec3 sampleHdrCAS(vec2 uv, float sharpness) {
	vec3 cM = max(texture(u_hdrTex, uv).rgb, vec3(0.0));
	float peakM = max(cM.r, max(cM.g, cM.b));
	if(sharpness <= 0.01 || peakM >= 2.2) {
		return cM;
	}
	vec2 texel = 0.85 / vec2(max(textureSize(u_hdrTex, 0), ivec2(1)));
	vec3 cN = max(texture(u_hdrTex, clamp(uv - vec2(0.0, texel.y), vec2(0.0005), vec2(0.9995))).rgb, vec3(0.0));
	vec3 cS = max(texture(u_hdrTex, clamp(uv + vec2(0.0, texel.y), vec2(0.0005), vec2(0.9995))).rgb, vec3(0.0));
	vec3 cW = max(texture(u_hdrTex, clamp(uv - vec2(texel.x, 0.0), vec2(0.0005), vec2(0.9995))).rgb, vec3(0.0));
	vec3 cE = max(texture(u_hdrTex, clamp(uv + vec2(texel.x, 0.0), vec2(0.0005), vec2(0.9995))).rgb, vec3(0.0));

	vec3 pM = cM / (1.0 + cM);
	vec3 pN = cN / (1.0 + cN);
	vec3 pS = cS / (1.0 + cS);
	vec3 pW = cW / (1.0 + cW);
	vec3 pE = cE / (1.0 + cE);

	vec3 mn = min(pM, min(min(pN, pS), min(pW, pE)));
	vec3 mx = max(pM, max(max(pN, pS), max(pW, pE)));
	vec3 amp = clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), vec3(0.0), vec3(1.0));
	vec3 w = -sqrt(amp) * mix(0.125, 0.20, clamp(sharpness, 0.0, 1.0));

	vec3 pSharp = clamp((pM + (pN + pS + pW + pE) * w) / max(1.0 + 4.0 * w, vec3(0.25)), mn, mx);
	vec3 cSharp = pSharp / max(vec3(1.0) - pSharp, vec3(1e-4));
	float highlightFade = 1.0 - smoothstep(1.1, 2.2, peakM);
	return mix(cM, cSharp, highlightFade);
}

void main() {
	float casSharpness = clamp(u.screenSize.z - 1.0, 0.0, 1.0);
	vec3 hdr = sampleHdrCAS(v_uv, casSharpness);

	if(u.screenSize.z < 0.5) {
		out_color = vec4(clamp(hdr, 0.0, 1.0), 1.0);
		return;
	}

	// Apply GTAO/SSAO to diffuse/indirect surfaces while preserving emissive torch/magic glow
	float ao = texture(u_aoTex, v_uv).r;
	float hdrLum = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
	float aoMask = 1.0 - smoothstep(0.50, 1.30, hdrLum);
	float aoFactor = mix(1.0, ao, aoMask * u.params.z);
	hdr *= aoFactor;

	// Add shadow-aware volumetric dungeon fog & torchlight god-rays in linear HDR space
	vec3 vol = max(texture(u_volTex, v_uv).rgb, vec3(0.0));
	hdr += vol * u.screenSize.w;

	// Combine multi-scale HDR bloom (tight torch core + wide atmospheric firelight halo)
	vec3 bloomNear = texture(u_bloomNearTex, v_uv).rgb;
	vec3 bloomWide = texture(u_bloomWideTex, v_uv).rgb;
	hdr += (bloomNear * 0.52 + bloomWide * 0.48) * u.params.y;

	// Hybrid Filmic Tonemap: Khronos PBR Neutral (hue & shadow detail) + gentle ACES Fitted (filmic depth & highlight roll-off)
	vec3 exposed = hdr * u.params.x;
	vec3 neutral = pbrNeutralToneMapping(exposed);
	vec3 filmic = acesFitted(exposed * 1.28);
	float lumaExp = dot(exposed, vec3(0.2126, 0.7152, 0.0722));
	float filmicWeight = mix(0.18, 0.42, smoothstep(0.04, 0.65, lumaExp));
	vec3 mapped = mix(neutral, filmic, filmicWeight);

	// Very subtle cool-shadow / warm-highlight subterranean depth
	float mappedLum = dot(mapped, vec3(0.2126, 0.7152, 0.0722));
	vec3 shadowTint = vec3(0.96, 0.99, 1.03);
	vec3 highlightTint = vec3(1.02, 1.00, 0.98);
	mapped *= mix(shadowTint, highlightTint, smoothstep(0.05, 0.60, mappedLum));

	// Gentle cinematic vignette
	vec2 centered = v_uv * 2.0 - 1.0;
	float vig = 1.0 - dot(centered, centered) * 0.045;
	mapped *= clamp(vig, 0.88, 1.0);

	// Exact linear -> sRGB + optional user gamma adjustment
	vec3 srgb = linearToSrgb(clamp(mapped, 0.0, 1.0));
	if(abs(u.params.w - 1.0) > 1e-3) {
		srgb = pow(max(srgb, vec3(0.0)), vec3(1.0 / max(u.params.w, 0.1)));
	}

	// Triangular Interleaved Gradient Noise dithering to eliminate 8-bit shadow banding
	vec2 px = v_uv * u.screenSize.xy;
	float dither = (ign(px) + ign(px + vec2(13.0, 29.0)) - 1.0) * (0.75 / 255.0);
	srgb = clamp(srgb + vec3(dither), 0.0, 1.0);

	out_color = vec4(srgb, 1.0);
}
