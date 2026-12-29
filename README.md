# Arx Reborn `0.4-beta`

Modern open-source remaster fork of **Arx Fatalis** (built on **Arx Libertatis**) targeting **macOS Apple Silicon (Metal)** and **Windows x64 (Vulkan / D3D12 via SDL3 `SDL_GPU`)**, preserving 100% of Arkane Studios' original art direction and save-file compatibility (`v1.005`).

Licensed under **GPL-3.0-or-later** with Arkane Studios' original additional terms — see [COPYING](COPYING), [LICENSE](LICENSE), and [AUTHORS](AUTHORS). You need your own legal copy of *Arx Fatalis* (Steam or GOG) for the original `.pak` game data files.

---

## Highlights in `0.4-beta`

### Graphics & Metal/Vulkan Pipeline
- **Native `SDL3` + `SDL_GPU` Renderer:** Linear HDR (`R11G11B10_UFLOAT`), Cook-Torrance PBR per-pixel lighting (up to 32 dynamic lights), 4-light `3072×2048` `D16_UNORM` shadow atlas with alpha-cutout & static caster hash caching, GTAO, dual-scale Bloom, volumetric torch fog, and ACES/PBR Neutral filmic tonemapping.
- **Wave 1 — Frame Purity & Light Physics:** Replaced 2002 floating blob shadows with real GPU shadows, restored Apple TBDR hardware Early-Z on opaque textures (`DDS_ALPHA_MODE_OPAQUE`), added single-pass depth-gated silhouette Edge-AA + CAS without softening 2D Retina UI or `4×` PBR textures, added 3-zone room ambient specular + Water 2.0 Fresnel reflections, fog attenuation on additive fire/magic, and higher decal limits.
- **Wave 2 — Persistent Room Buffers & Native `glTF 2.0 (.glb)` Mesh Overrides:** Eliminated per-frame CPU vertex buffer locks on dry rooms; added a zero-dependency C++20 `.glb` loader (`--no-glb` for A/B comparison) and Blender remaster pipeline (`tools/remaster_meshes/`) for weapons, shields, torches, barrels, potions, and movable props while keeping `.ftl` authoritative for combat hitboxes and sockets.
- **Cool Laptop Thermal Profile:** Separate 3D internal render scale (`50%–100%`, default `72%`) with native `100%` Retina 2D HUD/fonts, `BC7/BC5/BC1` hardware DDS texture streaming (`tools/remaster_textures/compress_dds.cpp`), and quality presets (`Eco / Cool Laptop / Ultra`) in **Options → Render**.

### Gameplay, Physics, Audio & Immersive Sim QoL
- **NPC Physics & Ballistic Player Movement:** FPS-independent critically damped hit reactions, 3D gaze tracking with stealth awareness, friendly yielding, thrown-prop stagger/distraction, parabolic jumps with coyote time & jump buffering, and 1st-person melee triangle hit detection + camera impulse + blade trails.
- **3D Dungeon Acoustics & Retina Rune Casting:** Fixed OpenAL Soft `HRTF` device reset, added room-aware `EFX` reverb presets (chambers, caves, crypts, taverns, underwater), and upgraded rune stroke recognition (`2048`-point HiDPI buffer).
- **Wave 3 — Immersive Sim QoL (`Options → Interface → Remaster QoL`):**
  - **Continuous Light Gem:** Stays visible while sneaking/crouching/hidden/invisible, displaying smooth exposure against the exact engine stealth threshold (`50%` notch) and lit-torch warning.
  - **Smart Auto-Keyring:** Double-clicking locked doors or chests automatically matches keys from your keyring or backpack without ever re-locking unlocked doors.
  - **Upgraded Precast Quick-Slots `[1][2][3]`:** Keycap badges, live mana affordability colors, mana cost on click, and right-click / `Shift + 1/2/3` slot dismissal (100% save-compatible `SAVED_MAX_PRECAST = 3`).

### Wave 4 — Zero-Config Steam / GOG First-Run Setup
- Automatic discovery of *Arx Fatalis* installs across **Steam** (including secondary drives parsed from `libraryfolders.vdf`), **GOG Galaxy**, **Heroic**, and macOS `/Applications`.
- **Interactive First-Run Setup Wizard:** If `.pak` files are not found automatically, Arx Reborn opens a native folder picker (macOS Cocoa `NSOpenPanel` / Windows `SHBrowseForFolderW`), validates `data.pak`, `sfx.pak`, `loc.pak`, `speech.pak`, saves the path to `data.dirs`, and launches immediately without restarting.
- Diagnostic CLI check: `arx --check-data` and `arx --list-dirs`.

---

## Quick Start

1. Own and install **Arx Fatalis** via **Steam** or **GOG**.
2. Launch **`Arx Reborn.app`** (macOS Apple Silicon) or **`arx.exe`** (Windows x64).
3. If your copy is in a standard Steam or GOG directory, Arx Reborn detects it automatically. Otherwise, follow the first-run folder picker to point to your *Arx Fatalis* folder once.

### Building from Source (macOS Apple Silicon)

```bash
brew install cmake ninja boost freetype sdl3 libepoxy cppunit glm openal-soft
./scripts/package-macos.sh
./build-release/arxtest
```

### Useful CLI Flags

- `--check-data` — print detected data directories and `.pak` status and exit.
- `--data-dir <DIR>` — mount an additional game data or mod directory.
- `--remaster-quality <0|1|2>` — override thermal preset (`0=Eco`, `1=Cool Laptop`, `2=Ultra`).
- `--render-scale <50..100>` — override 3D internal render scale (2D HUD stays native Retina).
- `--no-postprocess` / `--no-glb` — toggle HDR/PBR post-processing or `.glb` mesh overrides for A/B testing.

---

## Credits & License

Arx Reborn is a fork of [Arx Libertatis](https://arx-libertatis.org/), based on the publicly released *Arx Fatalis* source code by Arkane Studios SA. All source changes are licensed under **GPL-3.0-or-later** (see [COPYING](COPYING) and [LICENSE](LICENSE)).
