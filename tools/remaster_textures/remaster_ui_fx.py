#!/usr/bin/env python3
# Copyright 2026 Arx Reborn Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Arx Reborn — Full-Game 2D HUD, Inventory Icons, Spellbook, Menus, Particles, Maps & .cin Cutscenes
4x AI Remaster Pipeline (Apple Silicon MPS / CUDA / CPU).

Complements `remaster_all.py` (which remasters all ~2,391 solid/cutout 3D world & character textures)
by cleanly upscaling and deblocking the remaining ~925 2D, UI, particle, map, loading-screen,
and cinematic assets into `mods/remaster/` WITHOUT generating _normal.png / _orm.png maps:
  1. `graph/interface/**` — main menu, HUD bars, cursors, spellbook, questbook, rune tabs,
     character sheet, inventory frames, and all 30 `.cin` story illustrations (`illust/*.tga`).
  2. `graph/obj3d/interactive/**` — all item & equipment inventory icons (`*[icon].bmp`, etc.).
  3. `graph/particles/**` + `graph/obj3d/textures/{(fx)_*,[sfx]_*,[dust]_*,spells/*}` —
     all fire, magic flare, explosion, smoke, healing, blood, and water particle sprites
     (preserving exact zero black floor so additive HDR Bloom never draws rectangular boxes).
  4. `graph/levels/level*/{loading,map}.*` — all 25 level loading screens & parchment minimaps.
"""

from __future__ import annotations

import argparse
from concurrent.futures import Future, ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

import numpy as np
from PIL import Image
from scipy.ndimage import binary_dilation, distance_transform_edt, gaussian_filter
import spandrel
import torch


OBJ3D_FX_PREFIXES = ("(fx)", "[sfx]", "[dust]")


def is_no_colorkey_bmp(rel_posix: str) -> bool:
	"""
	Exact set of .bmp paths loaded with TextureContainer::NoColorKey in the C++ engine
	(opaque black ink/backgrounds that must NOT be converted to alpha=0).
	"""
	low = rel_posix.lower()
	stem_no_ext = os.path.splitext(low)[0]
	if low.startswith("graph/levels/level") and Path(stem_no_ext).name in ("loading", "map"):
		return True
	if stem_no_ext in (
		"graph/interface/book/character_sheet/char_creation_bg",
		"graph/interface/menus/menu_main_background",
		"misc/logo",
		"graph/particles/enviro",
		"graph/particles/smoke",
		"graph/particles/fire",
		"graph/particles/fire2",
		"graph/particles/lumignon",
		"graph/particles/lumignon2",
		"graph/particles/plasm",
	):
		return True
	pname = Path(stem_no_ext).name
	if low.startswith("graph/particles/") and (
		pname.startswith("new_blood") or (pname.startswith("shine") and pname[5:].isdigit())
	):
		return True
	return False


def classify_2d_asset(rel_posix: str) -> str | None:
	"""
	Returns asset category ('cinematic', 'particle', 'ui_opaque', 'ui_cutout') or None to skip.
	"""
	low = rel_posix.lower()
	ext = os.path.splitext(low)[1]
	if ext not in (".bmp", ".jpg", ".jpeg", ".tga"):
		return None
	if low.endswith(("_normal.png", "_orm.png")):
		return None
	if low.startswith("editor/"):
		return None

	# Inside graph/obj3d/textures, ONLY pick the additive spell/FX sprites skipped by remaster_all.py
	if low.startswith("graph/obj3d/textures/"):
		sub = low[len("graph/obj3d/textures/") :]
		if sub.startswith("refinement/") or sub.startswith("unused/"):
			return None
		fname = Path(sub).name
		if sub.startswith("spells/") or any(fname.startswith(p) for p in OBJ3D_FX_PREFIXES):
			return "particle"
		return None

	if low.startswith("graph/interface/illustrations/illust/"):
		return "cinematic"

	if low.startswith("graph/particles/"):
		return "particle"

	if low.startswith(("graph/interface/", "graph/obj3d/interactive/", "graph/levels/", "misc/")):
		if ext == ".bmp" and not is_no_colorkey_bmp(low):
			return "ui_cutout"
		return "ui_opaque"

	return None


def ensure_paks_extracted(steam_dir: Path, arxunpak_bin: Path, extract_dir: Path) -> Path:
	marker = extract_dir / ".ui_paks_extracted"
	if marker.is_file() and (extract_dir / "graph" / "interface").is_dir():
		return extract_dir
	extract_dir.mkdir(parents=True, exist_ok=True)
	for pak_name in ("data.pak", "data2.pak", "LOC_default.pak", "LOC.pak"):
		for candidate in (steam_dir / pak_name, steam_dir / pak_name.lower(), steam_dir / pak_name.upper()):
			if candidate.is_file():
				subprocess.run(
					[str(arxunpak_bin), f"--output-dir={extract_dir}", str(candidate)],
					check=True,
					stdout=subprocess.DEVNULL,
				)
				break
	marker.write_text("ok\n", encoding="utf-8")
	return extract_dir


def collect_2d_targets(extract_dir: Path, filters: list[str]) -> list[tuple[Path, str]]:
	items: list[tuple[Path, str]] = []
	low_filters = [f.lower() for f in filters]
	for dp, _, filenames in os.walk(extract_dir):
		for fn in sorted(filenames):
			full = Path(dp) / fn
			rel = full.relative_to(extract_dir).as_posix()
			cat = classify_2d_asset(rel)
			if cat is None:
				continue
			if low_filters and not any(flt in rel.lower() for flt in low_filters):
				continue
			items.append((full, cat))
	items.sort(key=lambda pair: pair[0].relative_to(extract_dir).as_posix().lower())
	return items


def pad_edge(arr: np.ndarray, pad: int) -> np.ndarray:
	if pad <= 0:
		return arr
	if arr.ndim == 3:
		return np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode="edge")
	return np.pad(arr, ((pad, pad), (pad, pad)), mode="edge")


def run_tiled_upscale(
	model_desc: spandrel.ImageModelDescriptor,
	rgb_f32: np.ndarray,
	device: torch.device,
	use_fp16: bool,
	pad: int = 12,
	max_tile: int = 384,
) -> np.ndarray:
	scale = model_desc.scale
	eff_pad = min(pad, max(4, min(rgb_f32.shape[0], rgb_f32.shape[1]) // 2))
	padded = pad_edge(rgb_f32, eff_pad)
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
					wy = torch.ones((oy1 - oy0, 1), device=device, dtype=torch.float32)
					wx = torch.ones((1, ox1 - ox0), device=device, dtype=torch.float32)
					f = overlap * scale
					if y0 > 0 and (oy1 - oy0) > 2 * f:
						wy[:f, 0] = torch.linspace(0.05, 1.0, f, device=device)
					if y1 < ph and (oy1 - oy0) > 2 * f:
						wy[-f:, 0] = torch.linspace(1.0, 0.05, f, device=device)
					if x0 > 0 and (ox1 - ox0) > 2 * f:
						wx[0, :f] = torch.linspace(0.05, 1.0, f, device=device)
					if x1 < pw and (ox1 - ox0) > 2 * f:
						wx[0, -f:] = torch.linspace(1.0, 0.05, f, device=device)
					w2d = (wy * wx).unsqueeze(0).unsqueeze(0)
					acc[:, :, oy0:oy1, ox0:ox1] += p_out * w2d
					wgt[:, :, oy0:oy1, ox0:ox1] += w2d
			out_t = acc / torch.clamp(wgt, min=1e-5)

	out_np = out_t.squeeze(0).float().clamp(0.0, 1.0).cpu().numpy().transpose(1, 2, 0)
	sp = eff_pad * scale
	return out_np[sp : ph * scale - sp, sp : pw * scale - sp]


def preserve_lowfreq_color_edge(upscaled_f32: np.ndarray, ref_rgb_u8: np.ndarray) -> np.ndarray:
	h4, w4 = upscaled_f32.shape[:2]
	ref_pil = Image.fromarray(ref_rgb_u8, mode="RGB").resize((w4, h4), resample=Image.Resampling.BILINEAR)
	ref_f32 = np.asarray(ref_pil, dtype=np.float32) / 255.0
	sigma = 14.0
	low_ref = np.stack([gaussian_filter(ref_f32[:, :, c], sigma=sigma, mode="nearest") for c in range(3)], axis=-1)
	low_up = np.stack([gaussian_filter(upscaled_f32[:, :, c], sigma=sigma, mode="nearest") for c in range(3)], axis=-1)
	return np.clip(upscaled_f32 + (low_ref - low_up) * 0.50, 0.0, 1.0)


def extract_colorkey_and_dilate(rgb_u8: np.ndarray) -> tuple[np.ndarray, np.ndarray | None]:
	is_key = (rgb_u8[:, :, 0] == 0) & (rgb_u8[:, :, 1] == 0) & (rgb_u8[:, :, 2] == 0)
	if not np.any(is_key):
		return rgb_u8, None
	if np.all(is_key):
		return rgb_u8, np.zeros(rgb_u8.shape[:2], dtype=np.uint8)
	alpha = np.where(is_key, 0, 255).astype(np.uint8)
	_, idx = distance_transform_edt(is_key, return_distances=True, return_indices=True)
	return rgb_u8[idx[0], idx[1]], alpha


def upscale_cutout_alpha(alpha_u8: np.ndarray, scale: int, sharpness: float = 2.1) -> np.ndarray:
	pad = min(8, max(2, min(alpha_u8.shape) // 4))
	padded = pad_edge(alpha_u8, pad)
	up_w = padded.shape[1] * scale
	up_h = padded.shape[0] * scale
	up_a = np.asarray(Image.fromarray(padded, mode="L").resize((up_w, up_h), resample=Image.Resampling.BICUBIC), dtype=np.float32) / 255.0
	sp = pad * scale
	cropped = up_a[sp : up_h - sp, sp : up_w - sp]
	sharpened = np.clip((cropped - 0.5) * sharpness + 0.5, 0.0, 1.0)
	return np.rint(sharpened * 255.0).astype(np.uint8)


def file_sha256(path: Path) -> str:
	h = hashlib.sha256()
	with path.open("rb") as f:
		for chunk in iter(lambda: f.read(65536), b""):
			h.update(chunk)
	return h.hexdigest()


def select_device(requested: str) -> torch.device:
	if requested != "auto":
		return torch.device(requested)
	if torch.backends.mps.is_available():
		return torch.device("mps")
	if torch.cuda.is_available():
		return torch.device("cuda")
	return torch.device("cpu")


def process_ui_fx(args: argparse.Namespace) -> int:
	device = select_device(args.device)
	extract_dir = ensure_paks_extracted(Path(args.steam_dir), Path(args.arxunpak), Path(args.extract_dir))
	out_root = Path(args.output_dir)
	out_root.mkdir(parents=True, exist_ok=True)

	manifest_path = out_root / "remaster_ui_manifest.json"
	manifest: dict[str, str] = {}
	if manifest_path.is_file() and not args.force:
		try:
			manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
		except Exception:
			manifest = {}

	targets = collect_2d_targets(extract_dir, args.filter or [])
	if args.limit and args.limit > 0:
		targets = targets[: args.limit]

	print(f"[arx-remaster-ui] Device={device} | Found {len(targets)} target 2D/UI/FX/Cinematic assets", flush=True)
	if not targets:
		return 0

	models_dir = Path(args.models_dir)
	upscaler_path = Path(args.upscaler_model) if args.upscaler_model else (models_dir / "4x-PBRify_RPLKSRd_V3.pth")
	if not upscaler_path.is_file():
		raise FileNotFoundError(f"Required upscaler weight not found: {upscaler_path}")

	up_model = spandrel.ModelLoader(device=device).load_from_file(str(upscaler_path))
	up_model.eval()
	use_fp16 = False
	if up_model.supports_half and device.type in ("mps", "cuda"):
		up_model.model.half()
		use_fp16 = True

	pipeline_sig = f"ui_v1:{upscaler_path.name}"
	t0 = time.perf_counter()
	processed = 0
	skipped_cached = 0
	pending_saves: list[Future[None]] = []

	def save_pil(img: Image.Image, dst: Path) -> None:
		img.save(dst, format="PNG", compress_level=2)

	with ThreadPoolExecutor(max_workers=6) as save_pool:
		for idx, (src_path, cat) in enumerate(targets, start=1):
			rel = src_path.relative_to(extract_dir)
			rel_posix = rel.as_posix()
			out_dir = out_root / rel.parent
			out_dir.mkdir(parents=True, exist_ok=True)
			out_png = out_dir / f"{rel.stem}.png"

			sig = f"{pipeline_sig}:{cat}:{file_sha256(src_path)}"
			if not args.force and manifest.get(rel_posix) == sig and out_png.is_file():
				skipped_cached += 1
				continue

			with Image.open(src_path) as im:
				ext = src_path.suffix.lower()
				# Note: all 30 .cin .tga illustrations are opaque (sylib_arbre.tga has dummy 0 alpha!)
				if cat == "cinematic":
					rgb_u8 = np.asarray(im.convert("RGB"), dtype=np.uint8)
					alpha_u8: np.ndarray | None = None
				elif im.mode == "RGBA":
					rgba = np.asarray(im, dtype=np.uint8)
					rgb_u8 = rgba[:, :, :3]
					alpha_u8 = rgba[:, :, 3]
				else:
					rgb_u8 = np.asarray(im.convert("RGB"), dtype=np.uint8)
					alpha_u8 = None

			h, w = rgb_u8.shape[:2]

			if cat == "ui_cutout" and alpha_u8 is None:
				rgb_in, alpha_u8 = extract_colorkey_and_dilate(rgb_u8)
			else:
				rgb_in = rgb_u8

			up_f32 = run_tiled_upscale(
				up_model,
				rgb_in.astype(np.float32) / 255.0,
				device=device,
				use_fp16=use_fp16,
				pad=12 if cat != "cinematic" else 16,
				max_tile=384 if cat == "cinematic" else 320,
			)
			up_f32 = preserve_lowfreq_color_edge(up_f32, rgb_in)

			if cat == "particle":
				# Preserve pure zero black background on additive fire/flare/magic sprites so HDR Bloom
				# never renders a faint rectangular box around flames or sparks!
				orig_black = (rgb_u8[:, :, 0] == 0) & (rgb_u8[:, :, 1] == 0) & (rgb_u8[:, :, 2] == 0)
				if np.any(orig_black):
					black_mask_4x = np.asarray(
						Image.fromarray((~orig_black).astype(np.uint8) * 255, mode="L").resize(
							(w * 4, h * 4), resample=Image.Resampling.BILINEAR
						),
						dtype=np.float32,
					) / 255.0
					# Smoothly zero out neural ringing inside the original black void
					fade = np.clip(black_mask_4x * 1.35 - 0.04, 0.0, 1.0)
					up_f32 = up_f32 * fade[:, :, None]

				up_u8 = np.rint(np.clip(up_f32, 0.0, 1.0) * 255.0).astype(np.uint8)
				if ext == ".bmp" and not is_no_colorkey_bmp(rel_posix) and np.any(orig_black):
					raw_alpha = np.where(orig_black, 0, 255).astype(np.uint8)
					up_a = upscale_cutout_alpha(raw_alpha, scale=4, sharpness=1.6)
					up_u8 = np.where((up_a > 0)[:, :, None], up_u8, 0)
					out_img = Image.fromarray(np.dstack([up_u8, up_a]), mode="RGBA")
				else:
					out_img = Image.fromarray(up_u8, mode="RGB")

			elif cat == "ui_cutout" and alpha_u8 is not None:
				up_u8 = np.rint(np.clip(up_f32, 0.0, 1.0) * 255.0).astype(np.uint8)
				up_a = upscale_cutout_alpha(alpha_u8, scale=4, sharpness=2.1)
				near_opaque = binary_dilation(up_a > 0, iterations=2)
				up_u8 = np.where(near_opaque[:, :, None], up_u8, 0)
				out_img = Image.fromarray(np.dstack([up_u8, up_a]), mode="RGBA")

			elif cat == "cinematic":
				up_u8 = np.rint(np.clip(up_f32, 0.0, 1.0) * 255.0).astype(np.uint8)
				out_img = Image.fromarray(up_u8, mode="RGB")
				# Cap giant panoramic .cin illustrations (e.g. 4295x820 -> 17180x3280) to <= 8192px
				# so every GPU supports seamless single-texture rendering in CinematicTexture!
				max_dim = max(out_img.width, out_img.height)
				if max_dim > 8192:
					ratio = 8192.0 / float(max_dim)
					new_w = max(1, int(round(out_img.width * ratio)))
					new_h = max(1, int(round(out_img.height * ratio)))
					out_img = out_img.resize((new_w, new_h), resample=Image.Resampling.LANCZOS)

			else:
				up_u8 = np.rint(np.clip(up_f32, 0.0, 1.0) * 255.0).astype(np.uint8)
				if alpha_u8 is not None:
					up_a = upscale_cutout_alpha(alpha_u8, scale=4, sharpness=1.8)
					out_img = Image.fromarray(np.dstack([up_u8, up_a]), mode="RGBA")
				else:
					out_img = Image.fromarray(up_u8, mode="RGB")

			pending_saves.append(save_pool.submit(save_pil, out_img, out_png))
			if len(pending_saves) >= 32:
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
				rem = max(0, len(targets) - idx) / max(rate, 1e-4)
				manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
				print(
					f"[arx-remaster-ui] {idx:3d}/{len(targets)} | +{processed} new ({skipped_cached} cached) "
					f"| {rate:5.2f} tex/s | ETA {rem:5.1f}s | last={rel_posix} ({w}x{h} -> {out_img.width}x{out_img.height}, {cat})",
					flush=True,
				)
				if device.type == "mps" and processed % 200 == 0:
					torch.mps.empty_cache()

		for fut in pending_saves:
			fut.result()
		pending_saves.clear()

	manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
	print(
		f"[arx-remaster-ui] DONE in {time.perf_counter() - t0:.1f}s — processed {processed} assets "
		f"({skipped_cached} cached) into {out_root}",
		flush=True,
	)
	return 0


def build_arg_parser() -> argparse.ArgumentParser:
	repo_root = Path(__file__).resolve().parents[2]
	default_steam = Path.home() / "Library" / "Application Support" / "Steam" / "steamapps" / "common" / "Arx Fatalis"
	p = argparse.ArgumentParser(description="Arx Reborn 2D HUD, Icons, Book, Particles, Maps & .cin 4x AI Remaster")
	p.add_argument("--steam-dir", default=os.environ.get("ARX_STEAM_DATA_DIR", str(default_steam)))
	p.add_argument("--arxunpak", default=str(repo_root / "build" / "arxunpak"))
	p.add_argument("--extract-dir", default=str(repo_root / "build" / "pak_cache"))
	p.add_argument("--models-dir", default=os.environ.get("ARX_PBRIFY_MODELS_DIR", ""))
	p.add_argument("--upscaler-model", default="")
	p.add_argument("--output-dir", default=str(repo_root / "mods" / "remaster"))
	p.add_argument("--device", default="auto", choices=["auto", "mps", "cuda", "cpu"])
	p.add_argument("--filter", action="append", help="Optional substring filter")
	p.add_argument("--limit", type=int, default=0)
	p.add_argument("--force", action="store_true")
	return p


if __name__ == "__main__":
	sys.exit(process_ui_fx(build_arg_parser().parse_args()))
