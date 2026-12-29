#!/usr/bin/env python3
# Copyright 2026 Arx Reborn Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Arx Reborn — Full-Game 3D Texture AI-PBR Remaster Pipeline (Apple Silicon MPS / CUDA / CPU).

Reads the player's local Arx Fatalis .pak archives (read-only, via arxunpak) and generates:
  - 4x deblocked & upscaled sRGB albedo (.png, preserving .bmp #000000 color-key alpha cleanly)
  - 4x OpenGL (+Y) tangent-space normal map (_normal.png) via 1x-PBRify_NormalV3
  - 4x physical ORM map (_orm.png: R=Cavity AO, G=Clamped Roughness, B=Metallic) via 1x-PBRify_RoughnessV2

Strict safety guarantees:
  1. Never modifies original Steam/GOG game archives.
  2. Excludes all 2D UI/HUD/font/cursor directories (graph/interface/, graph/particles/, etc.)
     so 2D UI pixel layout sizes (m_size) never break.
  3. Skips additive 3D spell/particle FX textures ((fx)_*, [sfx]_*, [dust]_*, spells/, refinement/).
  4. Applies circular wrap padding on tileable world surfaces so 4x tiles have zero border seams.
  5. Extracts exact #000000 BMP color-key into PNG alpha, dilates nearest opaque RGB across borders
     before neural upscaling (zero black halos), and zeroes RGB deep inside alpha==0 void.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
from concurrent.futures import Future, ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

import numpy as np
from PIL import Image
from scipy.ndimage import binary_dilation, distance_transform_edt, gaussian_filter
import spandrel
import torch


SKIP_SUBDIRS = {"refinement", "unused", "spells"}
SKIP_PREFIXES = ("(fx)", "[sfx]", "[dust]", "z-map_", "_z-map", "system_")

CLAMP_UV_PREFIXES = (
	"npc_",
	"item_",
	"items_",
	"fixinter_",
	"fix_",
	"[weapon]",
	"[leather]",
	"[paper]",
	"[plant]",
	"statue_",
	"[none]",
)


@dataclass(frozen=True)
class MaterialProfile:
	kind: str
	tileable: bool
	emit_pbr_maps: bool
	normal_strength: float
	rough_min: float
	rough_max: float
	rough_bias: float
	metallic_base: float
	ao_strength: float


def classify_texture(rel_posix: str) -> MaterialProfile:
	name = Path(rel_posix).name.lower()
	stem = Path(rel_posix).stem.lower()

	tileable = not any(name.startswith(p) for p in CLAMP_UV_PREFIXES)

	is_water = (
		("(water)" in name or "[water]" in name or "_water" in name or "cavewater" in name or "gobwater" in name)
		and "drop" not in name
		and "mud" not in name
		and "nocol" not in name
		and "bottle" not in name
	)
	is_lava = (
		("[lava]" in name or "(lava)" in name or "_lava" in name)
		and "stained_glass" not in name
	)
	if is_water:
		return MaterialProfile("water", True, False, 0.0, 0.14, 0.25, 0.0, 0.0, 0.0)
	if is_lava:
		return MaterialProfile("lava", True, False, 0.0, 0.80, 0.94, 0.0, 0.0, 0.0)

	if (
		not name.startswith("npc_")
		and any(
			k in name
			for k in (
				"[metal]", "[iron]", "[weapon]", "(weapon)", "_metal", "door_lock",
				"grid", "chain", "sword", "sabre", "dagger", "shield", "mithril", "mythril",
				"gold_ring", "silver_ring", "gold_cup", "lingot",
			)
		)
	):
		is_precious = any(k in name for k in ("gold", "mithril", "silver", "jewel"))
		return MaterialProfile(
			kind="metal_precious" if is_precious else "metal",
			tileable=tileable,
			emit_pbr_maps=True,
			normal_strength=0.95,
			rough_min=0.24 if is_precious else 0.36,
			rough_max=0.58 if is_precious else 0.76,
			rough_bias=-0.08,
			metallic_base=0.88 if is_precious else 0.74,
			ao_strength=0.65,
		)

	if any(k in name for k in ("[ice]", "[glass]", "wet_stone", "wetstone", "crystal")):
		return MaterialProfile(
			kind="ice_glass",
			tileable=tileable,
			emit_pbr_maps=True,
			normal_strength=0.82,
			rough_min=0.16,
			rough_max=0.52,
			rough_bias=-0.15,
			metallic_base=0.0,
			ao_strength=0.45,
		)

	if name.startswith("npc_"):
		return MaterialProfile(
			kind="npc_organic",
			tileable=False,
			emit_pbr_maps=True,
			normal_strength=0.62,
			rough_min=0.70,
			rough_max=0.94,
			rough_bias=0.10,
			metallic_base=0.0,
			ao_strength=0.45,
		)

	if any(k in name for k in ("[fabric]", "(fabric)", "(fabrics)", "[leather]", "[paper]", "book", "tapestry")):
		return MaterialProfile(
			kind="fabric_leather",
			tileable=tileable,
			emit_pbr_maps=True,
			normal_strength=0.68,
			rough_min=0.74,
			rough_max=0.96,
			rough_bias=0.14,
			metallic_base=0.0,
			ao_strength=0.50,
		)

	if any(k in name for k in ("[wood]", "(wood)", "wood", "plank", "chest", "barrel", "door", "table", "bed")):
		return MaterialProfile(
			kind="wood",
			tileable=tileable,
			emit_pbr_maps=True,
			normal_strength=0.88,
			rough_min=0.62,
			rough_max=0.92,
			rough_bias=0.06,
			metallic_base=0.0,
			ao_strength=0.62,
		)

	if any(k in name for k in ("[soil]", "[sand]", "[organic]", "[plant]", "dirt", "mud", "moss", "earth")):
		return MaterialProfile(
			kind="soil_organic",
			tileable=tileable,
			emit_pbr_maps=True,
			normal_strength=0.90,
			rough_min=0.72,
			rough_max=0.96,
			rough_bias=0.12,
			metallic_base=0.0,
			ao_strength=0.68,
		)

	# Default: dungeon stone, masonry, rock, cobble, carved reliefs, props
	_ = stem
	return MaterialProfile(
		kind="stone",
		tileable=tileable,
		emit_pbr_maps=True,
		normal_strength=1.0,
		rough_min=0.64,
		rough_max=0.94,
		rough_bias=0.06,
		metallic_base=0.0,
		ao_strength=0.72,
	)


def should_skip_texture(rel_path: Path) -> bool:
	parts_lower = [p.lower() for p in rel_path.parts[:-1]]
	if any(p in SKIP_SUBDIRS for p in parts_lower):
		return True
	fname = rel_path.name.lower()
	if fname.endswith(("_normal.png", "_orm.png")):
		return True
	if rel_path.suffix.lower() not in (".jpg", ".jpeg", ".bmp", ".tga", ".png"):
		return True
	if any(fname.startswith(p) for p in SKIP_PREFIXES):
		return True
	return False


def extract_bmp_colorkey_and_dilate(rgb_u8: np.ndarray) -> tuple[np.ndarray, np.ndarray | None]:
	"""
	Matches Arx Fatalis Image::applyColorKeyToAlpha(Color::black) for .bmp textures:
	exact (R==0 & G==0 & B==0) pixels become alpha=0, and transparent RGB pixels are filled
	with the nearest opaque pixel color via Euclidean distance transform so 4x neural
	convolutions never bleed black halos into grates, chains, bars, cobwebs, or foliage.
	"""
	is_key = (rgb_u8[:, :, 0] == 0) & (rgb_u8[:, :, 1] == 0) & (rgb_u8[:, :, 2] == 0)
	if not np.any(is_key):
		return rgb_u8, None
	if np.all(is_key):
		alpha = np.zeros(rgb_u8.shape[:2], dtype=np.uint8)
		return rgb_u8, alpha

	alpha = np.where(is_key, 0, 255).astype(np.uint8)
	_, nearest_idx = distance_transform_edt(is_key, return_distances=True, return_indices=True)
	dilated = rgb_u8[nearest_idx[0], nearest_idx[1]]
	return dilated, alpha


def pad_array(arr: np.ndarray, pad: int, tileable: bool) -> np.ndarray:
	if pad <= 0:
		return arr
	h, w = arr.shape[:2]
	mode = "wrap" if (tileable and h >= 8 and w >= 8) else "edge"
	if arr.ndim == 3:
		return np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode=mode)
	return np.pad(arr, ((pad, pad), (pad, pad)), mode=mode)


def upscale_alpha_mask(alpha_u8: np.ndarray, scale: int, tileable: bool) -> np.ndarray:
	pad = min(8, max(2, min(alpha_u8.shape) // 4))
	padded = pad_array(alpha_u8, pad, tileable)
	pil_a = Image.fromarray(padded, mode="L")
	up_w = padded.shape[1] * scale
	up_h = padded.shape[0] * scale
	up_a = np.asarray(pil_a.resize((up_w, up_h), resample=Image.Resampling.BICUBIC), dtype=np.float32) / 255.0
	sp = pad * scale
	cropped = up_a[sp : up_h - sp, sp : up_w - sp]
	# Crisp anti-aliased alpha contour centered cleanly at 0.5 for engine alpha-cutout & shadow tests
	sharpened = np.clip((cropped - 0.5) * 2.1 + 0.5, 0.0, 1.0)
	return np.rint(sharpened * 255.0).astype(np.uint8)


def preserve_lowfreq_color(upscaled_f32: np.ndarray, ref_rgb_u8: np.ndarray, tileable: bool) -> np.ndarray:
	"""
	Gentle wavelet/low-frequency color balance preservation (0.55 blend at sigma=14px in 4x space)
	so neural deblocking/upscaling never shifts Arkane Studios' original stone/skin color palette.
	"""
	h4, w4 = upscaled_f32.shape[:2]
	ref_pil = Image.fromarray(ref_rgb_u8, mode="RGB").resize((w4, h4), resample=Image.Resampling.BILINEAR)
	ref_f32 = np.asarray(ref_pil, dtype=np.float32) / 255.0
	mode = "wrap" if tileable else "nearest"
	sigma = 14.0
	low_ref = np.stack([gaussian_filter(ref_f32[:, :, c], sigma=sigma, mode=mode) for c in range(3)], axis=-1)
	low_up = np.stack([gaussian_filter(upscaled_f32[:, :, c], sigma=sigma, mode=mode) for c in range(3)], axis=-1)
	corrected = np.clip(upscaled_f32 + (low_ref - low_up) * 0.55, 0.0, 1.0)
	return corrected


def run_tiled_model(
	model_desc: spandrel.ImageModelDescriptor,
	rgb_f32: np.ndarray,
	device: torch.device,
	use_fp16: bool,
	pad: int,
	tileable: bool,
	max_tile: int = 384,
) -> np.ndarray:
	"""
	Runs a Spandrel PyTorch model on HxWx3 float32 [0, 1] with circular/edge padding
	and automatic overlap tiling for large 4x (1024x1024) maps so VRAM stays tiny and fast.
	"""
	scale = model_desc.scale
	eff_pad = min(pad, max(4, min(rgb_f32.shape[0], rgb_f32.shape[1]) // 2))
	padded = pad_array(rgb_f32, eff_pad, tileable)
	ph, pw = padded.shape[:2]

	dtype = torch.float16 if use_fp16 else torch.float32
	tensor = torch.from_numpy(np.ascontiguousarray(padded.transpose(2, 0, 1))).unsqueeze(0).to(device=device, dtype=dtype)

	with torch.no_grad():
		if ph <= max_tile and pw <= max_tile:
			out_t = model_desc.model(tensor)
		else:
			overlap = 24
			step = max_tile - overlap * 2
			out_h, out_w = ph * scale, pw * scale
			out_c = model_desc.output_channels
			acc = torch.zeros((1, out_c, out_h, out_w), device=device, dtype=torch.float32)
			wgt = torch.zeros((1, 1, out_h, out_w), device=device, dtype=torch.float32)

			ys = list(range(0, max(1, ph - overlap * 2), step))
			if ys[-1] + max_tile < ph:
				ys.append(max(0, ph - max_tile))
			xs = list(range(0, max(1, pw - overlap * 2), step))
			if xs[-1] + max_tile < pw:
				xs.append(max(0, pw - max_tile))

			for y0 in ys:
				y1 = min(ph, y0 + max_tile)
				for x0 in xs:
					x1 = min(pw, x0 + max_tile)
					patch = tensor[:, :, y0:y1, x0:x1]
					p_out = model_desc.model(patch).float()
					oy0, oy1 = y0 * scale, y1 * scale
					ox0, ox1 = x0 * scale, x1 * scale
					# Feather inner borders
					wy = torch.ones((oy1 - oy0, 1), device=device, dtype=torch.float32)
					wx = torch.ones((1, ox1 - ox0), device=device, dtype=torch.float32)
					f = overlap * scale
					if y0 > 0 and (oy1 - oy0) > 2 * f:
						ramp = torch.linspace(0.05, 1.0, f, device=device)
						wy[:f, 0] = ramp
					if y1 < ph and (oy1 - oy0) > 2 * f:
						ramp = torch.linspace(1.0, 0.05, f, device=device)
						wy[-f:, 0] = ramp
					if x0 > 0 and (ox1 - ox0) > 2 * f:
						ramp = torch.linspace(0.05, 1.0, f, device=device)
						wx[0, :f] = ramp
					if x1 < pw and (ox1 - ox0) > 2 * f:
						ramp = torch.linspace(1.0, 0.05, f, device=device)
						wx[0, -f:] = ramp
					w2d = (wy * wx).unsqueeze(0).unsqueeze(0)
					acc[:, :, oy0:oy1, ox0:ox1] += p_out * w2d
					wgt[:, :, oy0:oy1, ox0:ox1] += w2d
			out_t = acc / torch.clamp(wgt, min=1e-5)

	out_np = out_t.squeeze(0).float().clamp(0.0, 1.0).cpu().numpy().transpose(1, 2, 0)
	sp = eff_pad * scale
	return out_np[sp : ph * scale - sp, sp : pw * scale - sp]


def build_opengl_normal_and_orm(
	albedo_f32: np.ndarray,
	raw_normal_dx: np.ndarray,
	raw_rough: np.ndarray,
	alpha_u8: np.ndarray | None,
	profile: MaterialProfile,
) -> tuple[np.ndarray, np.ndarray]:
	"""
	Converts PBRify DirectX normal_dx (+Y = down) into normalized OpenGL (+Y = up) _normal.png
	and builds physically calibrated _orm.png (R=Cavity AO, G=Roughness, B=Metallic).
	"""
	mode = "wrap" if profile.tileable else "nearest"

	# 1. DirectX -> OpenGL tangent-space normal (+X right, +Y up, +Z out)
	nx = (raw_normal_dx[:, :, 0] * 2.0 - 1.0) * profile.normal_strength
	ny = -(raw_normal_dx[:, :, 1] * 2.0 - 1.0) * profile.normal_strength
	nz = np.maximum(raw_normal_dx[:, :, 2] * 2.0 - 1.0, 0.15)

	# Light 0.65px Gaussian polish (matches PBRify_Remix chaiNNer 0.8px smoothing without losing grit)
	nx = gaussian_filter(nx, sigma=0.65, mode=mode)
	ny = gaussian_filter(ny, sigma=0.65, mode=mode)

	# Flatten normal cleanly on transparent cutout void so mipmaps don't fringe normals at grate edges
	if alpha_u8 is not None:
		opa = (alpha_u8.astype(np.float32) / 255.0)[:, :, None]
		nx = nx * opa[:, :, 0]
		ny = ny * opa[:, :, 0]

	inv_len = 1.0 / np.sqrt(np.maximum(nx * nx + ny * ny + nz * nz, 1e-8))
	nx *= inv_len
	ny *= inv_len
	nz *= inv_len

	normal_u8 = np.stack(
		[
			np.rint(np.clip(nx * 0.5 + 0.5, 0.0, 1.0) * 255.0),
			np.rint(np.clip(ny * 0.5 + 0.5, 0.0, 1.0) * 255.0),
			np.rint(np.clip(nz * 0.5 + 0.5, 0.5, 1.0) * 255.0),
		],
		axis=-1,
	).astype(np.uint8)

	# 2. Cavity Ambient Occlusion (R) from multi-scale normal divergence + mortar crevice darkness
	dnx_dx = np.gradient(nx, axis=1)
	dny_dy = -np.gradient(ny, axis=0)  # image y is -v, while ny is +Y = -v
	concavity = np.clip(dnx_dx + dny_dy, 0.0, 1.2)
	cav_fine = gaussian_filter(concavity, sigma=1.1, mode=mode)
	cav_mid = gaussian_filter(concavity, sigma=3.0, mode=mode)

	luma = albedo_f32[:, :, 0] * 0.2126 + albedo_f32[:, :, 1] * 0.7152 + albedo_f32[:, :, 2] * 0.0722
	local_luma = gaussian_filter(luma, sigma=6.0, mode=mode)
	dark_crevice = np.clip((local_luma - luma) / np.maximum(local_luma, 0.06), 0.0, 0.8)

	ao_drop = (cav_fine * 0.34 + cav_mid * 0.28 + dark_crevice * 0.26) * profile.ao_strength
	ao = np.clip(1.0 - ao_drop, 0.52, 1.0)

	# 3. Physically clamped Roughness (G) — guarantees matte dungeon stone/skin/fabric (zero plastic glare!)
	r_gray = raw_rough[:, :, 0] if raw_rough.ndim == 3 else raw_rough
	r_adj = np.clip(r_gray + profile.rough_bias + dark_crevice * 0.14, 0.0, 1.0)
	roughness = profile.rough_min + (profile.rough_max - profile.rough_min) * np.clip(r_adj, 0.0, 1.0)
	roughness = np.clip(roughness, profile.rough_min, profile.rough_max)

	# 4. Metallic (B) — reduced inside dark rust/dirt crevices on metals, 0.0 on all dielectrics
	if profile.metallic_base > 0.01:
		clean_metal = np.clip((luma - 0.04) / 0.18, 0.20, 1.0) * (1.0 - dark_crevice * 0.65)
		metallic = np.clip(profile.metallic_base * clean_metal, 0.0, 0.95)
	else:
		metallic = np.zeros_like(roughness)

	if alpha_u8 is not None:
		void_mask = alpha_u8 < 16
		ao = np.where(void_mask, 1.0, ao)
		roughness = np.where(void_mask, 0.85, roughness)
		metallic = np.where(void_mask, 0.0, metallic)

	orm_u8 = np.stack(
		[
			np.rint(ao * 255.0),
			np.rint(roughness * 255.0),
			np.rint(metallic * 255.0),
		],
		axis=-1,
	).astype(np.uint8)

	return normal_u8, orm_u8


def ensure_pak_extracted(steam_dir: Path, arxunpak_bin: Path, extract_dir: Path) -> Path:
	tex_root = extract_dir / "graph" / "obj3d" / "textures"
	if tex_root.is_dir() and any(tex_root.iterdir()):
		return tex_root
	extract_dir.mkdir(parents=True, exist_ok=True)
	for pak_name in ("data.pak", "data2.pak"):
		pak_path = steam_dir / pak_name
		if pak_path.is_file():
			subprocess.run(
				[str(arxunpak_bin), f"--output-dir={extract_dir}", str(pak_path)],
				check=True,
				stdout=subprocess.DEVNULL,
			)
	if not tex_root.is_dir():
		raise FileNotFoundError(f"Failed to locate extracted textures under {tex_root}")
	return tex_root


def collect_textures(tex_root: Path, filters: list[str]) -> list[Path]:
	results: list[Path] = []
	lowered_filters = [f.lower() for f in filters]
	for dp, _, filenames in os.walk(tex_root):
		for fn in sorted(filenames):
			full = Path(dp) / fn
			rel = full.relative_to(tex_root)
			if should_skip_texture(rel):
				continue
			if lowered_filters:
				rel_low = rel.as_posix().lower()
				stem_low = rel.stem.lower()
				if not any(flt in rel_low or flt == stem_low for flt in lowered_filters):
					continue
			results.append(full)
	results.sort(key=lambda p: p.relative_to(tex_root).as_posix().lower())
	return results


def select_device(requested: str) -> torch.device:
	if requested != "auto":
		return torch.device(requested)
	if torch.backends.mps.is_available():
		return torch.device("mps")
	if torch.cuda.is_available():
		return torch.device("cuda")
	return torch.device("cpu")


def load_spandrel_model(path: Path, device: torch.device, want_fp16: bool) -> tuple[spandrel.ImageModelDescriptor, bool]:
	desc = spandrel.ModelLoader(device=device).load_from_file(str(path))
	desc.eval()
	use_fp16 = False
	if want_fp16 and desc.supports_half and device.type in ("mps", "cuda"):
		desc.model.half()
		use_fp16 = True
	return desc, use_fp16


def file_sha256(path: Path) -> str:
	h = hashlib.sha256()
	with path.open("rb") as f:
		for chunk in iter(lambda: f.read(65536), b""):
			h.update(chunk)
	return h.hexdigest()


def process_all(args: argparse.Namespace) -> int:
	device = select_device(args.device)
	tex_root = ensure_pak_extracted(Path(args.steam_dir), Path(args.arxunpak), Path(args.extract_dir))
	out_tex_root = Path(args.output_dir) / "graph" / "obj3d" / "textures"
	out_tex_root.mkdir(parents=True, exist_ok=True)

	manifest_path = Path(args.output_dir) / "remaster_manifest.json"
	manifest: dict[str, str] = {}
	if manifest_path.is_file() and not args.force:
		try:
			manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
		except Exception:
			manifest = {}

	targets = collect_textures(tex_root, args.filter or [])
	if args.limit and args.limit > 0:
		targets = targets[: args.limit]

	print(
		f"[arx-remaster] Device={device} | Found {len(targets)} target 3D textures "
		f"| Output={out_tex_root}",
		flush=True,
	)
	if not targets:
		return 0

	models_dir = Path(args.models_dir)
	upscaler_path = Path(args.upscaler_model) if args.upscaler_model else (models_dir / "4x-PBRify_RPLKSRd_V3.pth")
	normal_path = Path(args.normal_model) if args.normal_model else (models_dir / "PBRify_Remix-1.7.2" / "Models" / "1x-PBRify_NormalV3.pth")
	rough_path = Path(args.roughness_model) if args.roughness_model else (models_dir / "PBRify_Remix-1.7.2" / "Models" / "1x-PBRify_RoughnessV2.pth")

	for req in (upscaler_path, normal_path, rough_path):
		if not req.is_file():
			raise FileNotFoundError(f"Required PBRify model weight not found: {req}")

	t_load = time.perf_counter()
	up_model, up_fp16 = load_spandrel_model(upscaler_path, device, want_fp16=True)
	norm_model, norm_fp16 = load_spandrel_model(normal_path, device, want_fp16=True)
	rough_model, rough_fp16 = load_spandrel_model(rough_path, device, want_fp16=True)
	print(
		f"[arx-remaster] Loaded models in {time.perf_counter() - t_load:.2f}s: "
		f"Upscaler={upscaler_path.name}(fp16={up_fp16}), "
		f"Normal={normal_path.name}(fp16={norm_fp16}), "
		f"Roughness={rough_path.name}(fp16={rough_fp16})",
		flush=True,
	)

	pipeline_sig = f"v1:{upscaler_path.name}:{normal_path.name}:{rough_path.name}"
	t0 = time.perf_counter()
	processed = 0
	skipped_cached = 0
	pending_saves: list[Future[None]] = []

	def save_png(arr: np.ndarray, mode: str, dst: Path) -> None:
		Image.fromarray(arr, mode=mode).save(dst, format="PNG", compress_level=2)

	with ThreadPoolExecutor(max_workers=6) as save_pool:
		for idx, src_path in enumerate(targets, start=1):
			rel = src_path.relative_to(tex_root)
			rel_posix = rel.as_posix()
			profile = classify_texture(rel_posix)

			out_dir = out_tex_root / rel.parent
			out_dir.mkdir(parents=True, exist_ok=True)
			stem = rel.stem
			out_albedo = out_dir / f"{stem}.png"
			out_normal = out_dir / f"{stem}_normal.png"
			out_orm = out_dir / f"{stem}_orm.png"

			sig = f"{pipeline_sig}:{profile.kind}:{file_sha256(src_path)}"
			expected_files_ok = out_albedo.is_file() and (
				(not profile.emit_pbr_maps) or (out_normal.is_file() and out_orm.is_file())
			)
			if not args.force and manifest.get(rel_posix) == sig and expected_files_ok:
				skipped_cached += 1
				continue

			with Image.open(src_path) as im:
				ext = src_path.suffix.lower()
				if im.mode == "RGBA":
					rgba = np.asarray(im, dtype=np.uint8)
					rgb_u8 = rgba[:, :, :3]
					alpha_u8: np.ndarray | None = rgba[:, :, 3]
				else:
					rgb_u8 = np.asarray(im.convert("RGB"), dtype=np.uint8)
					alpha_u8 = None

			if ext == ".bmp" and alpha_u8 is None:
				rgb_for_up, alpha_u8 = extract_bmp_colorkey_and_dilate(rgb_u8)
			else:
				rgb_for_up = rgb_u8

			h, w = rgb_for_up.shape[:2]
			rgb_f32 = rgb_for_up.astype(np.float32) / 255.0

			up_pad = 16 if profile.tileable else 12
			up_f32 = run_tiled_model(
				up_model,
				rgb_f32,
				device=device,
				use_fp16=up_fp16,
				pad=up_pad,
				tileable=profile.tileable,
				max_tile=320,
			)
			up_f32 = preserve_lowfreq_color(up_f32, rgb_for_up, tileable=profile.tileable)
			up_u8 = np.rint(np.clip(up_f32, 0.0, 1.0) * 255.0).astype(np.uint8)

			up_alpha_u8: np.ndarray | None = None
			if alpha_u8 is not None:
				up_alpha_u8 = upscale_alpha_mask(alpha_u8, scale=up_model.scale, tileable=profile.tileable)
				near_opaque = binary_dilation(up_alpha_u8 > 0, iterations=2)
				up_u8 = np.where(near_opaque[:, :, None], up_u8, 0)
				rgba_out = np.dstack([up_u8, up_alpha_u8])
				pending_saves.append(save_pool.submit(save_png, rgba_out, "RGBA", out_albedo))
			else:
				pending_saves.append(save_pool.submit(save_png, up_u8, "RGB", out_albedo))

			if profile.emit_pbr_maps:
				pbr_pad = 16 if profile.tileable else 12
				raw_norm = run_tiled_model(
					norm_model,
					up_f32,
					device=device,
					use_fp16=norm_fp16,
					pad=pbr_pad,
					tileable=profile.tileable,
					max_tile=1152,
				)
				raw_rough = run_tiled_model(
					rough_model,
					up_f32,
					device=device,
					use_fp16=rough_fp16,
					pad=pbr_pad,
					tileable=profile.tileable,
					max_tile=1152,
				)
				norm_u8, orm_u8 = build_opengl_normal_and_orm(
					albedo_f32=up_f32,
					raw_normal_dx=raw_norm,
					raw_rough=raw_rough,
					alpha_u8=up_alpha_u8,
					profile=profile,
				)
				pending_saves.append(save_pool.submit(save_png, norm_u8, "RGB", out_normal))
				pending_saves.append(save_pool.submit(save_png, orm_u8, "RGB", out_orm))
			else:
				for stale in (out_normal, out_orm):
					if stale.is_file():
						stale.unlink()

			if len(pending_saves) >= 36:
				for fut in pending_saves:
					fut.result()
				pending_saves.clear()

			manifest[rel_posix] = sig
			processed += 1

			if processed % 100 == 0 or idx == len(targets):
				for fut in pending_saves:
					fut.result()
				pending_saves.clear()
				elapsed = max(1e-3, time.perf_counter() - t0)
				rate = processed / elapsed
				rem_count = max(0, len(targets) - idx)
				rem = rem_count / max(rate, 1e-4)
				manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
				print(
					f"[arx-remaster] {idx:4d}/{len(targets)} | +{processed} new ({skipped_cached} cached) "
					f"| {rate:5.2f} tex/s | ETA {rem:5.1f}s | last={rel_posix} ({w}x{h} -> {w*4}x{h*4}, {profile.kind})",
					flush=True,
				)
				if device.type == "mps" and processed % 200 == 0:
					torch.mps.empty_cache()

		for fut in pending_saves:
			fut.result()
		pending_saves.clear()

	manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
	total_dt = time.perf_counter() - t0
	print(
		f"[arx-remaster] DONE in {total_dt:.1f}s — processed {processed} textures "
		f"({skipped_cached} cached) into {out_tex_root}",
		flush=True,
	)
	return 0


def build_arg_parser() -> argparse.ArgumentParser:
	repo_root = Path(__file__).resolve().parents[2]
	default_steam = Path.home() / "Library" / "Application Support" / "Steam" / "steamapps" / "common" / "Arx Fatalis"
	p = argparse.ArgumentParser(description="Arx Reborn Full-Game 3D Texture AI-PBR Remaster Pipeline")
	p.add_argument("--steam-dir", default=os.environ.get("ARX_STEAM_DATA_DIR", str(default_steam)))
	p.add_argument("--arxunpak", default=str(repo_root / "build" / "arxunpak"))
	p.add_argument("--extract-dir", default=str(repo_root / "build" / "pak_cache"))
	p.add_argument("--models-dir", default=os.environ.get("ARX_PBRIFY_MODELS_DIR", ""))
	p.add_argument("--upscaler-model", default="")
	p.add_argument("--normal-model", default="")
	p.add_argument("--roughness-model", default="")
	p.add_argument("--output-dir", default=str(repo_root / "mods" / "remaster"))
	p.add_argument("--device", default="auto", choices=["auto", "mps", "cuda", "cpu"])
	p.add_argument("--filter", action="append", help="Substring or stem filter (repeatable) for vertical-slice testing")
	p.add_argument("--limit", type=int, default=0, help="Max textures to process (0 = all)")
	p.add_argument("--force", action="store_true", help="Reprocess even if cached in remaster_manifest.json")
	return p


if __name__ == "__main__":
	sys.exit(process_all(build_arg_parser().parse_args()))
