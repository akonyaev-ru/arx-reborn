# Arx Reborn — Full-Game 3D Texture AI-PBR Pipeline (`tools/remaster_textures/`)

Reproducible local batch tool that upgrades all `~2,400` 3D world, prop, weapon, and character textures from a player's own legal *Arx Fatalis* `.pak` archives (`data.pak`, `data2.pak`) into `mods/remaster/` without modifying the original game directory or shipping copyrighted assets in Git.

## What It Generates

For every 3D texture under `graph/obj3d/textures/` (excluding 2D HUD/UI `graph/interface/`, `refinement/`, and additive spell FX sprites `(fx)_*`, `[sfx]_*`, `[dust]_*`):

1. **`<name>.png` (4× Deblocked sRGB Albedo):**
   - Upscaled 4× (`64×64 → 256×256`, `128×128 → 512×512`, `256×256 → 1024×1024`) via **CC0 `4x-PBRify_RPLKSRd_V3`** (`PLKSR` game-texture deblocking network) with low-frequency wavelet color preservation so Arkane Studios' original palette never shifts.
   - Uses `16 px` **circular wrap padding** on tileable world materials (`l1_*..l7_*`, `[stone]`, `[wood]`, `[metal]`, `[fabric]`, `[soil]`, `[water]`, `[lava]`) for zero 1-pixel tile border seams, and edge-clamp padding on UV-unwrapped entity atlases (`npc_*`, `item_*`, `fixinter_*`, `[weapon]*`).
   - Extracts exact `#000000` `.bmp` color-keys into clean 8-bit PNG alpha, dilating nearest opaque RGB across borders via Euclidean distance transform prior to neural upscaling (zero black fringes on iron grates, chains, prison bars, cobwebs, and foliage) while zeroing RGB deep inside `alpha == 0` void.
2. **`<name>_normal.png` (4× OpenGL `+Y` Tangent-Space Normal Map):**
   - Generated from the 4× upscaled albedo via **CC0 `1x-PBRify_NormalV3`**, converted from DirectX (`-Y`) to normalized OpenGL (`+X` right, `+Y` up, `+Z` out) matching `arx_legacy.frag`'s exact UV-Jacobian tangent frame.
3. **`<name>_orm.png` (4× Physical Occlusion / Roughness / Metallic Map):**
   - `R`: Multi-scale Cavity Ambient Occlusion from normal divergence and mortar/crack crevices.
   - `G`: Neural roughness (`1x-PBRify_RoughnessV2`) clamped to physically realistic material ranges (`[0.64, 0.94]` matte dungeon stone, `[0.70, 0.94]` organic NPC skin/cloth, `[0.62, 0.92]` wood, `[0.24, 0.76]` metals, `[0.16, 0.52]` ice/wet stone) — zero plastic glare.
   - `B`: Metallic factor (`0.74–0.88` on clean iron/steel/gold/mithril reduced inside dark rust crevices; `0.0` on all dielectrics).
   - Skipped automatically for animated `[water]` and `[lava]` surfaces where `arx_legacy.frag` evaluates live 4-octave ripples, Fresnel reflections, and HDR magma emission.

## Usage

1. Download the CC0 `PBRify_Remix v1.7.2` + `4x-PBRify_RPLKSRd_V3.pth` weights from [Kim2091/PBRify_Remix](https://github.com/Kim2091/PBRify_Remix/releases) and [Kim2091/Kim2091-Models](https://github.com/Kim2091/Kim2091-Models/releases).
2. Install Python 3.11+ dependencies (`torch` with Apple `mps` or NVIDIA `cuda`, `spandrel`, `pillow`, `numpy`, `scipy`).
3. Run from the repository root:

```bash
python3 tools/remaster_textures/remaster_all.py \
  --steam-dir="/path/to/Arx Fatalis" \
  --models-dir="/path/to/pbrify-models"
```

`scripts/run-dev.sh` automatically mounts `mods/remaster/` above `data.pak` / `data2.pak` when present. Re-runs resume incrementally via `mods/remaster/remaster_manifest.json`.
