# Arx Reborn — Full-Game 3D & 2D AI-PBR Remaster Pipeline (`tools/remaster_textures/`)

Reproducible local batch tools that upgrade **100% of all 3D and 2D textures** (`3,312` source images → `8,024` remastered PNG assets) from a player's own legal *Arx Fatalis* `.pak` archives (`data.pak`, `data2.pak`, `LOC_default.pak`, `LOC.pak`) into `mods/remaster/` without modifying the original game directory or shipping copyrighted assets in Git.

## 1. 3D World, Props, Weapons & Characters (`remaster_all.py` — `2,391` textures → `7,103` PBR maps)

For every 3D texture under `graph/obj3d/textures/` (excluding 2D HUD/UI `graph/interface/`, `refinement/`, and additive spell FX sprites `(fx)_*`, `[sfx]_*`, `[dust]_*`, `spells/*`):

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

## 2. 2D HUD, Inventory Icons, Spellbook, Menus, Minimaps, Particles & `.cin` Cutscenes (`remaster_ui_fx.py` — `921` textures)

Upgrades all remaining 2D and FX assets (`<name>.png` without `_normal`/`_orm` sidecars; the C++ engine automatically decouples logical UI layout dimensions `m_size` from 4× GPU textures via `Image::loadDimensions` and renders `.cin` frames as single seamless GPU textures):

1. **Menus, HUD, Cursors, Spellbook & Character Sheet (`graph/interface/**`, `misc/`):** 4× deblocked parchment, leather frames, rune tabs, and crisp `#000000` color-keyed RGBA cutouts (respecting exact `TextureContainer::NoColorKey` opaque paths).
2. **All Inventory Item & Equipment Icons (`graph/obj3d/interactive/**/*[icon].bmp`):** `32×32 → 128×128` / `64×64 → 256×256` RGBA item icons paired with 4× Retina selection halos (`TextureContainer::CreateHalo`).
3. **All 25 Level Loading Screens & Dungeon Minimaps (`graph/levels/level*/{loading,map}.*`):** 4× opaque illustrations and parchment maps with exact logical pin coordinates in `MiniMap`.
4. **Additive Fire, Torch, Spell & Blood Particle Sprites (`graph/particles/**`, `graph/obj3d/textures/{(fx)_*,[sfx]_*,[dust]_*,spells/*}`):** 4× sprites with smooth black-floor clamping so additive HDR Bloom (`BlendOne, BlendOne`) never draws rectangular boxes around flames or magic flares.
5. **All 30 Story `.cin` Cutscene Illustrations (`graph/interface/illustrations/illust/*.tga`):** 4× neural upscale capped to `<= 8192 px` for seamless single-texture GPU playback (fixing `sylib_arbre.tga`'s dummy zero alpha channel and eliminating 1998 Voodoo2 `256×256` tile seams).

## 3. Heavy Multi-Material NPC, Hero, Armor, Shield & Weapon Upgrade (`remaster_npc_equip.py` — `381` assets → `927` maps)

Upgrades all `273` 3D character, armor, shield, weapon, and ring UV atlases (`819` PBR maps) plus all `108` 2D equipment inventory icons (`*[icon].bmp`):

1. **Heavy Transformer Super-Resolution (`DRCT-L` + `DAT`, `0 px` UV shift):**
   - Clean `.bmp` sheets and equipment icons use **`4xNomos2_hq_drct-l`** (`DRCT-L`); compressed `.jpg` sheets use a `55/45` ensemble of **`4xNomos8kDAT` + `4xRealWebPhoto_v4_drct-l`** with low-frequency color-balance preservation.
2. **Per-Pixel Multi-Material Intrinsic PBR (`_orm.png`):**
   - Combines **`prs-eth/marigold-iid-appearance-v1-1`** (`de-lit Albedo`, `Roughness`, `Metallicity`) with chromaticity and micro-contrast separation so heterogeneous UV sheets keep organic faces/hands/beards/cloth/wood matte (`Metallic = 0.0`, `Roughness 0.63–0.95`) while chainmail links, plate armor, Ylside steel, crowns, shields, blades, and gold trims catch live 32-light Cook-Torrance GGX highlights (`Metallic 0.82–0.95`, `Roughness 0.24–0.50`).
3. **De-lit OpenGL (`+Y`) Tangent-Space Normal Maps (`_normal.png`):**
   - Evaluates `1x-PBRify_NormalV3` + `1x-PBRify_Height` on blended SR + Marigold de-lit albedo and scales relief per-pixel (`0.26×` smooth skin, `0.82×` cloth/leather/wood, `1.24×` armor/chainmail/blades).
4. **Polite macOS Metal Throttling (`--yield-ms`, default `45 ms` on `mps`):**
   - Runs `160×160` micro-tiles with `os.nice(15)` and explicit GPU sync/yield pauses so macOS `WindowServer` stays completely responsive during background batch runs.

## Usage

1. Download the CC0 `PBRify_Remix v1.7.2` + `4x-PBRify_RPLKSRd_V3.pth` weights from [Kim2091/PBRify_Remix](https://github.com/Kim2091/PBRify_Remix/releases) and [Kim2091/Kim2091-Models](https://github.com/Kim2091/Kim2091-Models/releases).
2. Install Python 3.11+ dependencies (`torch` with Apple `mps` or NVIDIA `cuda`, `spandrel`, `pillow`, `numpy`, `scipy`).
3. Run both scripts from the repository root:

```bash
# 1. All 2,391 3D world, prop, weapon & NPC textures -> 7,103 PBR maps
python3 tools/remaster_textures/remaster_all.py \
  --steam-dir="/path/to/Arx Fatalis" \
  --models-dir="/path/to/pbrify-models"

# 2. All 921 2D HUD, inventory icons, spellbook, particles, maps & .cin illustrations
python3 tools/remaster_textures/remaster_ui_fx.py \
  --steam-dir="/path/to/Arx Fatalis" \
  --models-dir="/path/to/pbrify-models"
```

`scripts/run-dev.sh` automatically mounts `mods/remaster/` above `data.pak` / `data2.pak` when present. Re-runs resume incrementally via `mods/remaster/remaster_manifest.json` and `mods/remaster/remaster_ui_manifest.json`.
