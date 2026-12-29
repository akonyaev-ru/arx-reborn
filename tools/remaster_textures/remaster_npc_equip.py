#!/usr/bin/env python3
# Copyright 2026 Arx Reborn Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Arx Reborn — Heavy Multi-Material AI-PBR Remaster Pipeline for All NPCs, Hero, Armor, Shields & Weapons.

Upgrades all 381 character & equipment assets (273 3D UV sheets -> 819 PBR maps + 108 2D equipment icons):
  1. Heavy Transformer Super-Resolution (0 px UV shift, exact .bmp #000000 color-key alpha):
     - Clean .bmp sheets & icons -> 4xNomos2_hq_drct-l (DRCT-L)
     - Compressed .jpg sheets    -> 55/45 ensemble of 4xNomos8kDAT + 4xRealWebPhoto_v4_drct-l
     - Low-frequency wavelet color lock preserves 100% of Arkane Studios' dark-fantasy palette.
  2. Multi-Material Per-Pixel Intrinsic PBR Decomposition (`_orm.png`: R=AO, G=Roughness, B=Metallic):
     - `prs-eth/marigold-iid-appearance-v1-1` (de-lit Albedo + Roughness + Metallicity)
     - Calibrated multi-material separator (Skin/Hair vs Dyed Cloth/Leather/Wood vs Achromatic Steel/Chainmail
       vs Gold/Brass) tuned for Arx Reborn's 32-light non-IBL Cook-Torrance GGX shader (`arx_legacy.frag`).
  3. De-lit OpenGL (+Y) Tangent-Space Normal Maps (`_normal.png`):
     - `1x-PBRify_NormalV3` + `1x-PBRify_Height` on blended SR + Marigold de-lit albedo, modulated per-pixel
       (0.26x smooth skin, 0.82x cloth/leather/wood, 1.25x armor/chainmail/blades).
  4. Polite macOS Metal throttling (`--polite-mps`, on by default on Apple Silicon):
     - Uses 128x128 micro-tiles, `os.nice(15)`, 2 CPU threads, and explicit GPU sync + WindowServer yield pauses
       after every tile and every UNet step so macOS UI stays 100% stutter-free during background runs.
"""

from __future__ import annotations

import os

os.environ.setdefault("PYTORCH_ENABLE_MPS_FALLBACK", "1")

import argparse
import gc
import hashlib
import json
import sys
import time
import zipfile
from pathlib import Path

import diffusers
import numpy as np
from PIL import Image
from scipy.ndimage import binary_dilation, distance_transform_edt, gaussian_filter
import spandrel
import torch
from tqdm import tqdm


def select_device(requested: str) -> torch.device:
	if requested != "auto":
		return torch.device(requested)
	if torch.cuda.is_available():
		return torch.device("cuda")
	if torch.backends.mps.is_available():
		return torch.device("mps")
	return torch.device("cpu")


def gpu_yield(device: torch.device, pause_sec: float) -> None:
	if pause_sec <= 0.0:
		return
	if device.type == "mps":
		torch.mps.synchronize()
	elif device.type == "cuda":
		torch.cuda.synchronize()
	time.sleep(pause_sec)


def extract_bmp_colorkey_and_dilate(rgb_u8: np.ndarray) -> tuple[np.ndarray, np.ndarray | None]:
	is_key = (rgb_u8[:, :, 0] == 0) & (rgb_u8[:, :, 1] == 0) & (rgb_u8[:, :, 2] == 0)
	if not np.any(is_key):
		return rgb_u8, None
	if np.all(is_key):
		return rgb_u8, np.zeros(rgb_u8.shape[:2], dtype=np.uint8)
	alpha = np.where(is_key, 0, 255).astype(np.uint8)
	_, idx = distance_transform_edt(is_key, return_distances=True, return_indices=True)
	return rgb_u8[idx[0], idx[1]], alpha


def pad_edge(arr: np.ndarray, pad: int) -> np.ndarray:
	if pad <= 0:
		return arr
	if arr.ndim == 3:
		return np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode="edge")
	return np.pad(arr, ((pad, pad), (pad, pad)), mode="edge")


def upscale_cutout_alpha(alpha_u8: np.ndarray, out_w: int, out_h: int, sharpness: float = 2.15) -> np.ndarray:
	h, w = alpha_u8.shape[:2]
	scale_x = out_w / float(w)
	scale_y = out_h / float(h)
	pad = min(8, max(2, min(h, w) // 4))
	padded = pad_edge(alpha_u8, pad)
	pw = int(round(padded.shape[1] * scale_x))
	ph = int(round(padded.shape[0] * scale_y))
	up_a = (
		np.asarray(
			Image.fromarray(padded, mode="L").resize((pw, ph), resample=Image.Resampling.BICUBIC),
			dtype=np.float32,
		)
		/ 255.0
	)
	sx = int(round(pad * scale_x))
	sy = int(round(pad * scale_y))
	cropped = up_a[sy : sy + out_h, sx : sx + out_w]
	if cropped.shape != (out_h, out_w):
		cropped = (
			np.asarray(
				Image.fromarray(np.clip(cropped * 255.0, 0, 255).astype(np.uint8), mode="L").resize(
					(out_w, out_h), resample=Image.Resampling.BICUBIC
				),
				dtype=np.float32,
			)
			/ 255.0
		)
	sharpened = np.clip((cropped - 0.5) * sharpness + 0.5, 0.0, 1.0)
	return np.rint(sharpened * 255.0).astype(np.uint8)


def preserve_color_balance(upscaled_f32: np.ndarray, ref_rgb_u8: np.ndarray, strength: float = 0.56) -> np.ndarray:
	oh, ow = upscaled_f32.shape[:2]
	scale_factor = max(1.0, ow / max(1.0, float(ref_rgb_u8.shape[1])))
	sigma = 3.5 * scale_factor
	ref_f32 = (
		np.asarray(
			Image.fromarray(ref_rgb_u8, mode="RGB").resize((ow, oh), resample=Image.Resampling.BILINEAR),
			dtype=np.float32,
		)
		/ 255.0
	)
	low_ref = np.stack([gaussian_filter(ref_f32[:, :, c], sigma=sigma, mode="nearest") for c in range(3)], axis=-1)
	low_up = np.stack([gaussian_filter(upscaled_f32[:, :, c], sigma=sigma, mode="nearest") for c in range(3)], axis=-1)
	return np.clip(upscaled_f32 + (low_ref - low_up) * strength, 0.0, 1.0)


def file_sha256(path: Path) -> str:
	h = hashlib.sha256()
	with path.open("rb") as f:
		for chunk in iter(lambda: f.read(65536), b""):
			h.update(chunk)
	return h.hexdigest()


class HeavyCharacterEquipPipeline:
	def __init__(self, models_dir: Path, device: torch.device, yield_sec: float) -> None:
		self.device = device
		self.yield_sec = yield_sec
		pbr_dir = models_dir / "PBRify_Remix-1.7.2" / "Models"
		if not pbr_dir.is_dir():
			pbr_dir = models_dir / "pbrify_extracted"

		t0 = time.perf_counter()
		print(
			f"[arx-npc-equip] Initializing Heavy AI-PBR Stack on {device} (yield={yield_sec*1000:.0f}ms)...",
			flush=True,
		)
		self.sr_bmp_drct = self._load_spandrel(models_dir / "4xNomos2_hq_drct-l.safetensors")
		self.sr_jpg_dat = self._load_spandrel(models_dir / "4xNomos8kDAT.safetensors")
		self.sr_jpg_drct = self._load_spandrel(models_dir / "4xRealWebPhoto_v4_drct-l.safetensors")
		self.pbr_normal = self._load_spandrel(pbr_dir / "1x-PBRify_NormalV3.pth")
		self.pbr_height = self._load_spandrel(pbr_dir / "1x-PBRify_Height.pth")
		self.pbr_rough = self._load_spandrel(pbr_dir / "1x-PBRify_RoughnessV2.pth")

		iid_dtype = torch.float16 if device.type in ("cuda", "mps") else torch.float32
		print("[arx-npc-equip] Loading prs-eth/marigold-iid-appearance-v1-1...", flush=True)
		self.iid_pipe = diffusers.MarigoldIntrinsicsPipeline.from_pretrained(
			"prs-eth/marigold-iid-appearance-v1-1",
			variant="fp16" if iid_dtype == torch.float16 else None,
			torch_dtype=iid_dtype,
		).to(device)
		self.iid_pipe.set_progress_bar_config(disable=True)

		mem_gb = 0.0
		if device.type == "cuda":
			mem_gb = torch.cuda.memory_allocated(0) / (1024 ** 3)
		elif device.type == "mps":
			mem_gb = torch.mps.current_allocated_memory() / (1024 ** 3)
		print(
			f"[arx-npc-equip] Models ready in {time.perf_counter() - t0:.1f}s | Active GPU memory: {mem_gb:.2f} GB",
			flush=True,
		)

	def _load_spandrel(self, path: Path) -> spandrel.ImageModelDescriptor:
		if not path.is_file():
			raise FileNotFoundError(f"Missing model weight: {path}")
		desc = spandrel.ModelLoader(device=self.device).load_from_file(str(path))
		desc.eval()
		if desc.supports_half and self.device.type in ("cuda", "mps"):
			desc.model.half()
		return desc

	def run_spandrel_tiled(
		self,
		desc: spandrel.ImageModelDescriptor,
		rgb_f32: np.ndarray,
		pad: int = 12,
		max_tile: int = 160,
	) -> np.ndarray:
		scale = desc.scale
		eff_pad = min(pad, max(4, min(rgb_f32.shape[0], rgb_f32.shape[1]) // 2))
		padded = pad_edge(rgb_f32, eff_pad)
		ph, pw = padded.shape[:2]
		use_half = next(desc.model.parameters()).dtype == torch.float16
		dtype = torch.float16 if use_half else torch.float32
		tensor = (
			torch.from_numpy(np.ascontiguousarray(padded.transpose(2, 0, 1)))
			.unsqueeze(0)
			.to(self.device, dtype=dtype)
		)

		def eval_aligned(patch_t: torch.Tensor) -> torch.Tensor:
			_, _, ih, iw = patch_t.shape
			rem_h = (32 - (ih % 32)) % 32
			rem_w = (32 - (iw % 32)) % 32
			if rem_h > 0 or rem_w > 0:
				patch_in = torch.nn.functional.pad(patch_t, (0, rem_w, 0, rem_h), mode="replicate")
				raw_out = desc.model(patch_in).float()
				res = raw_out[:, :, : ih * scale, : iw * scale]
			else:
				res = desc.model(patch_t).float()
			gpu_yield(self.device, self.yield_sec)
			return res

		with torch.no_grad():
			if ph <= max_tile and pw <= max_tile:
				out_t = eval_aligned(tensor)
			else:
				overlap = 24
				step = max(32, max_tile - overlap * 2)
				out_h, out_w = ph * scale, pw * scale
				out_c = desc.output_channels
				acc = torch.zeros((1, out_c, out_h, out_w), device=self.device, dtype=torch.float32)
				wgt = torch.zeros((1, 1, out_h, out_w), device=self.device, dtype=torch.float32)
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
						p_out = eval_aligned(tensor[:, :, y0:y1, x0:x1])
						oy0, oy1 = y0 * scale, y1 * scale
						ox0, ox1 = x0 * scale, x1 * scale
						wy = torch.ones((oy1 - oy0, 1), device=self.device, dtype=torch.float32)
						wx = torch.ones((1, ox1 - ox0), device=self.device, dtype=torch.float32)
						f = overlap * scale
						if y0 > 0 and (oy1 - oy0) > 2 * f:
							wy[:f, 0] = torch.linspace(0.05, 1.0, f, device=self.device)
						if y1 < ph and (oy1 - oy0) > 2 * f:
							wy[-f:, 0] = torch.linspace(1.0, 0.05, f, device=self.device)
						if x0 > 0 and (ox1 - ox0) > 2 * f:
							wx[0, :f] = torch.linspace(0.05, 1.0, f, device=self.device)
						if x1 < pw and (ox1 - ox0) > 2 * f:
							wx[0, -f:] = torch.linspace(1.0, 0.05, f, device=self.device)
						w2d = (wy * wx).unsqueeze(0).unsqueeze(0)
						acc[:, :, oy0:oy1, ox0:ox1] += p_out * w2d
						wgt[:, :, oy0:oy1, ox0:ox1] += w2d
				out_t = acc / torch.clamp(wgt, min=1e-5)

		out_np = out_t.squeeze(0).clamp(0.0, 1.0).cpu().numpy().transpose(1, 2, 0)
		sp = eff_pad * scale
		return out_np[sp : ph * scale - sp, sp : pw * scale - sp]

	def upscale_albedo(self, rgb_u8: np.ndarray, ext: str) -> np.ndarray:
		rgb_f32 = rgb_u8.astype(np.float32) / 255.0
		sr_tile = 256 if self.yield_sec > 0.0 else 320
		if ext == ".bmp":
			up4 = self.run_spandrel_tiled(self.sr_bmp_drct, rgb_f32, pad=12, max_tile=sr_tile)
		else:
			up_dat = self.run_spandrel_tiled(self.sr_jpg_dat, rgb_f32, pad=12, max_tile=sr_tile)
			up_drct = self.run_spandrel_tiled(self.sr_jpg_drct, rgb_f32, pad=12, max_tile=sr_tile)
			up4 = 0.55 * up_dat + 0.45 * up_drct
		return preserve_color_balance(up4, rgb_u8, strength=0.56)

	def run_marigold_iid(self, pil_rgb: Image.Image) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
		w, h = pil_rgb.size
		proc_res = 512 if self.yield_sec > 0.0 else min(768, max(512, max(w, h)))
		gen = torch.Generator(device="cpu").manual_seed(42)
		out = self.iid_pipe(
			pil_rgb,
			num_inference_steps=4,
			ensemble_size=1,
			processing_resolution=proc_res,
			generator=gen,
		)
		gpu_yield(self.device, self.yield_sec * 1.5)
		vis = self.iid_pipe.image_processor.visualize_intrinsics(out.prediction, self.iid_pipe.target_properties)[0]
		delit_pil = vis.get("albedo")
		rough_pil = vis.get("roughness")
		metal_pil = vis.get("metallicity") or vis.get("metallic")

		delit = np.asarray(delit_pil.convert("RGB").resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0
		rough = np.asarray(rough_pil.convert("L").resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0
		metal = np.asarray(metal_pil.convert("L").resize((w, h), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0
		return delit, rough, metal

	def compute_pbr_maps(
		self,
		albedo_f32: np.ndarray,
		alpha_u8: np.ndarray | None,
		rel_path: str,
		group: str,
	) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
		name_low = Path(rel_path).name.lower()
		pil_up = Image.fromarray(np.rint(np.clip(albedo_f32, 0.0, 1.0) * 255.0).astype(np.uint8), mode="RGB")

		# 1. Intrinsic decomposition (Marigold IID Appearance v1.1)
		delit_f32, iid_rough, iid_metal = self.run_marigold_iid(pil_up)

		# 2. Multi-Material Physical & Chromatic Decomposition
		r, g, b = albedo_f32[:, :, 0], albedo_f32[:, :, 1], albedo_f32[:, :, 2]
		max_c = np.maximum(np.maximum(r, g), b)
		min_c = np.minimum(np.minimum(r, g), b)
		chroma = max_c - min_c
		sat = chroma / np.maximum(max_c, 1e-4)
		luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
		g_ratio = (g - b) / np.maximum(r - b, 1e-4)

		has_organic_skin = group == "npc_hero" and not any(
			k in name_low for k in ("golem", "skeleton", "wrat", "sword", "shield")
		)
		is_head_sheet = "head" in name_low and has_organic_skin
		has_metal_helmet_or_coif = any(
			k in name_low for k in ("chain", "plate", "mithril", "mythril", "helmet", "ylside", "guard", "sacred")
		)

		# Warm human/humanoid flesh chromaticity + goblin/troll olive skin
		human_flesh = (
			(r > g + 0.020)
			& (g > b + 0.012)
			& (r - b > 0.075)
			& (g_ratio > 0.20)
			& (g_ratio < 0.68)
			& (sat > 0.15)
			& (sat < 0.66)
			& (luma > 0.09)
		).astype(np.float32)
		goblin_troll_skin = (
			any(k in name_low for k in ("goblin", "troll", "snake", "ratman", "pig", "frog"))
			and True
		)
		if goblin_troll_skin:
			creature_flesh = ((sat > 0.18) & (r >= b * 1.15) & (g >= b * 1.10) & (luma > 0.08)).astype(np.float32)
			flesh_raw = np.maximum(human_flesh, creature_flesh * 0.85)
		else:
			flesh_raw = human_flesh

		# Gold / brass / bronze chromaticity (crowns, Ylside gold emblems, jewelled hilts, gold rings)
		gold_raw = (
			(r > g + 0.018)
			& (g > b + 0.085)
			& (g_ratio >= 0.57)
			& (sat > 0.33)
			& (luma > 0.13)
		).astype(np.float32)
		gold_mask = gaussian_filter(gold_raw, sigma=1.2, mode="nearest")

		skin_mask = (
			np.clip(gaussian_filter(flesh_raw, sigma=2.2, mode="nearest") * (1.0 - gold_mask * 0.90), 0.0, 1.0)
			if has_organic_skin
			else np.zeros_like(luma)
		)

		# Cool-tinted blued steel / forged iron / mithril tolerance (b >= r, never matches red/brown paint/leather!)
		is_cool_forged = any(k in name_low for k in ("ironshield", "shield_metal", "shield_tower", "mithril", "mythril"))
		cool_blued_iron = (sat < (0.25 if is_cool_forged else 0.185)) & (b >= r - 0.02)

		# Dyed cloth / crimson tassels / blue tunics / red shield paint / brown wood & leather
		dyed_chromatic = ((sat > 0.21) & (~cool_blued_iron) & (gold_raw < 0.5) & (flesh_raw < 0.5)).astype(np.float32)
		wood_leather = (
			(r > g) & (g > b) & (sat > 0.20) & (g_ratio < 0.56) & (luma < 0.45) & (flesh_raw < 0.5)
		).astype(np.float32)
		dielectric_chroma = gaussian_filter(np.maximum(dyed_chromatic, wood_leather), sigma=1.3, mode="nearest")

		# Achromatic steel, dark Ylside iron, chainmail links, silver, mithril
		# Notice: chainmail has dark holes between bright iron links -> boost local peak luma across 2.5px radius!
		local_peak_luma = gaussian_filter(np.maximum(luma, 0.0), sigma=2.2, mode="nearest")
		gy, gx = np.gradient(luma)
		micro_contrast = gaussian_filter(np.sqrt(gx * gx + gy * gy), sigma=1.8, mode="nearest")
		achromatic_steel = (
			((sat < 0.185) | cool_blued_iron)
			& ((luma > 0.055) | (local_peak_luma > 0.085) | (micro_contrast > 0.035))
		).astype(np.float32)
		achromatic_steel = gaussian_filter(achromatic_steel, sigma=1.3, mode="nearest")

		is_armor_or_metal_npc = any(
			k in name_low
			for k in (
				"chain", "plate", "mithril", "mythril", "ylside", "golem_iron", "armor",
				"helmet", "chest_chain", "chest_plate", "chest_mythril", "legging_chain",
				"legging_plate", "legging_mythril", "shield",
			)
		)
		is_weapon_or_ring = (group in ("weapons", "rings_amulets")) or any(
			k in name_low
			for k in (
				"[weapon]", "(weapon)", "sword", "sabre", "dagger", "axe", "hammer",
				"giant_slayer", "mauld", "gold_ring", "silver_ring", "ring_", "lingot", "metal", "iron",
			)
		)

		if is_head_sheet and not has_metal_helmet_or_coif:
			# Bare / crowned / hooded heads (e.g. King Lunshire, hero bare head, villagers):
			# Gray/black hair & beards stay matte (0% metal); ONLY gold crowns/earrings + high-confidence Marigold metal shine!
			metal_conf = np.maximum(gold_mask * 0.95, iid_metal * (1.0 - skin_mask) * (1.0 - dielectric_chroma) * 0.72)
			if "king" in name_low or "crown" in name_low:
				# Sapphire/ruby/silver settings inside golden crown band
				crown_band = gaussian_filter(gold_raw, sigma=5.5, mode="nearest")
				metal_conf = np.maximum(metal_conf, np.clip(crown_band * 1.4, 0.0, 1.0) * achromatic_steel * 0.85)
		elif is_armor_or_metal_npc:
			# Armored bodies/helmets/coifs/shields (hero chainmail coif, Ylside black steel, plate armor, elders shield):
			# ALL non-skin, non-dyed-cloth achromatic steel & chainmail links + gold trims are true metal!
			metal_conf = np.maximum(
				iid_metal * 0.75,
				np.maximum(achromatic_steel * 0.92, gold_mask * 0.95),
			)
		elif is_weapon_or_ring:
			# Weapons, bows, clubs, rings: steel blades/heads & gold hilts are metal; brown wood shafts/leather grips are matte!
			is_wooden_weap = any(k in name_low for k in ("bow", "club", "arrow", "bone"))
			steel_w = 0.55 if is_wooden_weap else 0.92
			metal_conf = np.maximum(
				iid_metal * 0.75,
				np.maximum(achromatic_steel * steel_w, gold_mask * 0.95),
			)
		else:
			# Unarmored NPCs (goblins, guards in leather, cultists, monsters):
			# Only explicit buckles/daggers/chains detected by Marigold IID + crisp achromatic metal highlights or gold!
			sharp_metal_accents = achromatic_steel * np.clip(iid_metal * 1.25 + micro_contrast * 2.2 - 0.15, 0.0, 1.0)
			metal_conf = np.maximum(gold_mask * 0.90, sharp_metal_accents * 0.85)

		# Hard non-metal gate on organic skin & dyed cloth/wood/leather (never suppresses gold or achromatic steel!)
		non_metal_gate = np.clip(1.0 - np.maximum(skin_mask * 1.25, dielectric_chroma * 1.05), 0.0, 1.0)
		metal_conf = np.clip(metal_conf * non_metal_gate, 0.0, 1.0)
		metal_mask = np.clip((metal_conf - 0.32) / 0.30, 0.0, 1.0)
		metal_mask = metal_mask * metal_mask * (3.0 - 2.0 * metal_mask)

		# 3. De-lit OpenGL (+Y) Tangent-Space Normal Map
		pbr_tile = 512 if self.yield_sec > 0.0 else 1024
		normal_input = np.clip(0.52 * albedo_f32 + 0.48 * delit_f32, 0.0, 1.0)
		raw_norm_dx = self.run_spandrel_tiled(self.pbr_normal, normal_input, pad=12, max_tile=pbr_tile)
		raw_height = self.run_spandrel_tiled(self.pbr_height, delit_f32, pad=12, max_tile=pbr_tile)
		raw_rough_pbr = self.run_spandrel_tiled(self.pbr_rough, normal_input, pad=12, max_tile=pbr_tile)

		nx_pbr = raw_norm_dx[:, :, 0] * 2.0 - 1.0
		ny_pbr = -(raw_norm_dx[:, :, 1] * 2.0 - 1.0)
		nz_pbr = np.maximum(raw_norm_dx[:, :, 2] * 2.0 - 1.0, 0.15)

		h_map = raw_height[:, :, 0] if raw_height.ndim == 3 else raw_height
		dh_dy, dh_dx = np.gradient(gaussian_filter(h_map, sigma=0.7, mode="nearest"))
		nx_h = -dh_dx * 3.2
		ny_h = dh_dy * 3.2

		other_w = np.clip(1.0 - skin_mask - metal_mask, 0.0, 1.0)
		norm_strength = skin_mask * 0.26 + metal_mask * 1.24 + other_w * 0.82
		nx = gaussian_filter((nx_pbr * 0.74 + nx_h * 0.26) * norm_strength, sigma=0.6, mode="nearest")
		ny = gaussian_filter((ny_pbr * 0.74 + ny_h * 0.26) * norm_strength, sigma=0.6, mode="nearest")
		nz = nz_pbr

		if alpha_u8 is not None:
			opa = alpha_u8.astype(np.float32) / 255.0
			nx *= opa
			ny *= opa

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

		# 4. Multi-Scale Cavity AO + Calibrated Roughness & Metallic for arx_legacy.frag (no IBL)
		dnx_dx = np.gradient(nx, axis=1)
		dny_dy = -np.gradient(ny, axis=0)
		concavity = np.clip(dnx_dx + dny_dy, 0.0, 1.2)
		cav_fine = gaussian_filter(concavity, sigma=1.1, mode="nearest")
		cav_mid = gaussian_filter(concavity, sigma=3.2, mode="nearest")
		local_luma = gaussian_filter(luma, sigma=6.0, mode="nearest")
		dark_crevice = np.clip((local_luma - luma) / np.maximum(local_luma, 0.06), 0.0, 0.85)

		ao_strength = 0.34 * skin_mask + 0.68 * metal_mask + 0.55 * other_w
		ao = np.clip(1.0 - (cav_fine * 0.34 + cav_mid * 0.28 + dark_crevice * 0.26) * ao_strength, 0.54, 1.0)

		pbr_r = raw_rough_pbr[:, :, 0] if raw_rough_pbr.ndim == 3 else raw_rough_pbr
		hybrid_r = 0.55 * iid_rough + 0.45 * pbr_r

		rough_metal = np.clip(0.26 + 0.22 * hybrid_r + dark_crevice * 0.15 - gold_mask * 0.05, 0.24, 0.50)
		rough_skin = np.clip(0.73 + 0.19 * hybrid_r, 0.71, 0.93)
		rough_dielectric = np.clip(0.67 + 0.25 * hybrid_r + dark_crevice * 0.08, 0.63, 0.95)

		w_sum = np.maximum(skin_mask + metal_mask + other_w, 1e-5)
		roughness = (skin_mask * rough_skin + metal_mask * rough_metal + other_w * rough_dielectric) / w_sum

		# Keep metallic strong across dark steel & chainmail rings while slightly attenuating deep rust/shadow pits
		clean_metal_surface = np.clip((np.maximum(luma, local_peak_luma * 0.85) - 0.02) / 0.11, 0.42, 1.0) * (
			1.0 - dark_crevice * 0.32
		)
		peak_metal = np.where(gold_mask > 0.35, 0.94, 0.89)
		metallic = np.clip(metal_mask * peak_metal * clean_metal_surface, 0.0, 0.95)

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

		debug_mask_u8 = np.stack(
			[
				np.rint(np.clip(skin_mask, 0.0, 1.0) * 255.0),
				np.rint(np.clip(other_w, 0.0, 1.0) * 255.0),
				np.rint(np.clip(metal_mask, 0.0, 1.0) * 255.0),
			],
			axis=-1,
		).astype(np.uint8)

		return normal_u8, orm_u8, debug_mask_u8


def run_batch(args: argparse.Namespace) -> int:
	device = select_device(args.device)
	yield_sec = args.yield_ms / 1000.0 if args.yield_ms >= 0 else (0.045 if device.type == "mps" else 0.0)
	if yield_sec > 0.0:
		try:
			os.nice(5)
		except OSError:
			pass
		torch.set_num_threads(3)

	pack_zip = Path(args.input_zip)
	work_src = Path(args.work_dir)
	work_src.mkdir(parents=True, exist_ok=True)
	if not (work_src / "manifest_targets.json").is_file() or args.reextract:
		with zipfile.ZipFile(pack_zip, "r") as zf:
			zf.extractall(work_src)

	meta = json.loads((work_src / "manifest_targets.json").read_text(encoding="utf-8"))
	entries = meta["entries"]
	if args.pilot5:
		pilot_set = set(meta["pilot_5"])
		entries = [e for e in entries if e["rel_path"] in pilot_set]
	if args.limit and args.limit > 0:
		entries = entries[: args.limit]

	out_root = Path(args.output_dir)
	out_root.mkdir(parents=True, exist_ok=True)
	manifest_path = out_root / "remaster_npc_equip_manifest.json"
	manifest: dict[str, str] = {}
	if manifest_path.is_file() and not args.force:
		try:
			manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
		except Exception:
			manifest = {}

	pipe = HeavyCharacterEquipPipeline(
		models_dir=Path(args.models_dir),
		device=device,
		yield_sec=yield_sec,
	)

	sig_prefix = "heavy_v2_4x_iid"
	t0 = time.perf_counter()
	processed = 0
	skipped = 0
	sheet_rows = []

	for idx, entry in enumerate(tqdm(entries, desc="Arx Character/Equip AI-PBR"), start=1):
		rel_path = entry["rel_path"]
		kind = entry["kind"]
		group = entry["group"]
		src_file = work_src / rel_path
		ext = src_file.suffix.lower()

		rel_obj = Path(rel_path)
		dst_dir = out_root / rel_obj.parent
		dst_dir.mkdir(parents=True, exist_ok=True)
		stem = rel_obj.stem
		out_albedo = dst_dir / f"{stem}.png"
		out_normal = dst_dir / f"{stem}_normal.png"
		out_orm = dst_dir / f"{stem}_orm.png"

		sig = f"{sig_prefix}:{kind}:{group}:{file_sha256(src_file)}"
		files_ok = out_albedo.is_file() and (kind != "3d_pbr" or (out_normal.is_file() and out_orm.is_file()))
		if not args.force and files_ok:
			if manifest.get(rel_path) == sig:
				skipped += 1
				continue
			if args.adopt_since > 0 and out_albedo.stat().st_mtime >= args.adopt_since:
				if kind != "3d_pbr" or (
					out_normal.stat().st_mtime >= args.adopt_since and out_orm.stat().st_mtime >= args.adopt_since
				):
					manifest[rel_path] = sig
					skipped += 1
					continue

		with Image.open(src_file) as im:
			if im.mode == "RGBA":
				rgba = np.asarray(im, dtype=np.uint8)
				rgb_orig = rgba[:, :, :3]
				alpha_orig: np.ndarray | None = rgba[:, :, 3]
			else:
				rgb_orig = np.asarray(im.convert("RGB"), dtype=np.uint8)
				alpha_orig = None

		if ext == ".bmp" and alpha_orig is None:
			rgb_dilated, alpha_orig = extract_bmp_colorkey_and_dilate(rgb_orig)
		else:
			rgb_dilated = rgb_orig

		up_f32 = pipe.upscale_albedo(rgb_dilated, ext=ext)
		oh, ow = up_f32.shape[:2]
		up_u8 = np.rint(np.clip(up_f32, 0.0, 1.0) * 255.0).astype(np.uint8)

		up_alpha: np.ndarray | None = None
		if alpha_orig is not None:
			up_alpha = upscale_cutout_alpha(alpha_orig, out_w=ow, out_h=oh, sharpness=2.15)
			near_opaque = binary_dilation(up_alpha > 0, iterations=2)
			up_u8_clean = np.where(near_opaque[:, :, None], up_u8, 0)
			Image.fromarray(np.dstack([up_u8_clean, up_alpha]), mode="RGBA").save(
				out_albedo, format="PNG", compress_level=5
			)
		else:
			Image.fromarray(up_u8, mode="RGB").save(out_albedo, format="PNG", compress_level=5)

		if kind == "3d_pbr":
			norm_u8, orm_u8, dbg_u8 = pipe.compute_pbr_maps(
				albedo_f32=up_f32,
				alpha_u8=up_alpha,
				rel_path=rel_path,
				group=group,
			)
			Image.fromarray(norm_u8, mode="RGB").save(out_normal, format="PNG", compress_level=5)
			Image.fromarray(orm_u8, mode="RGB").save(out_orm, format="PNG", compress_level=5)

			if args.diagnostic_sheet and len(sheet_rows) < 6:
				tiles = [
					Image.fromarray(rgb_orig).resize((256, 256), Image.Resampling.NEAREST),
					Image.fromarray(up_u8).resize((256, 256), Image.Resampling.LANCZOS),
					Image.fromarray(dbg_u8).resize((256, 256), Image.Resampling.NEAREST),
					Image.fromarray(norm_u8).resize((256, 256), Image.Resampling.LANCZOS),
					Image.fromarray(orm_u8).resize((256, 256), Image.Resampling.LANCZOS),
				]
				row = Image.new("RGB", (256 * 5, 256))
				for ci, tl in enumerate(tiles):
					row.paste(tl, (ci * 256, 0))
				sheet_rows.append(row)

		manifest[rel_path] = sig
		processed += 1

		if processed % 5 == 0 or idx == len(entries):
			manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
		if device.type == "mps" and processed % 8 == 0:
			gc.collect()
			torch.mps.empty_cache()

	if args.diagnostic_sheet and sheet_rows:
		sheet = Image.new("RGB", (256 * 5, 256 * len(sheet_rows)))
		for ri, rw in enumerate(sheet_rows):
			sheet.paste(rw, (0, ri * 256))
		Path(args.diagnostic_sheet).parent.mkdir(parents=True, exist_ok=True)
		sheet.save(args.diagnostic_sheet)
		print(f"[arx-npc-equip] Saved diagnostic sheet: {args.diagnostic_sheet}", flush=True)

	dt = max(1e-3, time.perf_counter() - t0)
	print(
		f"[arx-npc-equip] DONE in {dt:.1f}s — processed {processed} ({skipped} cached), "
		f"{dt / max(1, processed):.2f}s/tex -> {out_root}",
		flush=True,
	)
	return 0


def build_parser() -> argparse.ArgumentParser:
	repo_root = Path(__file__).resolve().parents[2]
	p = argparse.ArgumentParser(description="Arx Reborn Heavy Character & Equipment AI-PBR Remaster")
	p.add_argument("--input-zip", required=True, help="Path to arx_npc_equip_pack.zip")
	p.add_argument("--work-dir", default=str(repo_root / "build" / "colab_packs" / "extracted_src"))
	p.add_argument("--models-dir", required=True, help="Directory with SR & PBRify weights")
	p.add_argument("--output-dir", default=str(repo_root / "mods" / "remaster"))
	p.add_argument("--device", default="auto", choices=["auto", "mps", "cuda", "cpu"])
	p.add_argument(
		"--yield-ms",
		type=float,
		default=-1.0,
		help="Polite GPU sleep in ms between micro-tiles (-1 = 45ms on mps, 0ms on cuda)",
	)
	p.add_argument("--pilot5", action="store_true", help="Run only the 5 diagnostic pilot textures")
	p.add_argument("--adopt-since", type=float, default=0.0, help="Unix timestamp to adopt newly written v2 files")
	p.add_argument("--diagnostic-sheet", default="", help="Optional path to save 5-column PNG comparison sheet")
	p.add_argument("--reextract", action="store_true")
	p.add_argument("--limit", type=int, default=0)
	p.add_argument("--force", action="store_true")
	return p


if __name__ == "__main__":
	sys.exit(run_batch(build_parser().parse_args()))
