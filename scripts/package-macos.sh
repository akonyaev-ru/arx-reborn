#!/usr/bin/env bash
# Copyright 2026 Arx Reborn Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds an optimized Release macOS Apple Silicon (arm64) application bundle:
#   dist/Arx Reborn.app
# Automatically discovers ~/Library/Application Support/Steam/steamapps/common/Arx Fatalis
# and mounts mods/remaster/ when present (pass --no-link-remaster for clean CI archives).

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ARX_RELEASE_BUILD_DIR:-$REPO_ROOT/build-release}"
DIST_DIR="${ARX_DIST_DIR:-$REPO_ROOT/dist}"
APP_BUNDLE="$DIST_DIR/Arx Reborn.app"
LINK_REMASTER=1

for arg in "$@"; do
  case "$arg" in
    --no-link-remaster) LINK_REMASTER=0 ;;
  esac
done

OPENAL_PREFIX="$(brew --prefix openal-soft 2>/dev/null || echo /opt/homebrew/opt/openal-soft)"

cmake -G Ninja -S "$REPO_ROOT" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DDEVELOPER=OFF \
  -DBUILD_TESTS=ON \
  -DWITH_SDL=3 \
  -DWERROR=OFF \
  -DICON_TYPE=none \
  -DBUILD_CRASHHANDLER=OFF \
  -DBUILD_CRASHREPORTER=OFF \
  -DBUILD_PROFILER=OFF \
  -DINSTALL_BLENDER_PLUGIN=OFF \
  -DOPENAL_LIBRARY="$OPENAL_PREFIX/lib/libopenal.dylib" \
  -DOPENAL_INCLUDE_DIR="$OPENAL_PREFIX/include/AL" \
  -UUSER_DIR -UDATA_DIR -UDATA_DIR_PREFIXES

cmake --build "$BUILD_DIR"

rm -rf "$APP_BUNDLE"
mkdir -p "$APP_BUNDLE/Contents/MacOS" "$APP_BUNDLE/Contents/Resources/data"

cp "$BUILD_DIR/arx" "$APP_BUNDLE/Contents/MacOS/arx"
if [[ -f "$BUILD_DIR/arxtool" ]]; then
  cp "$BUILD_DIR/arxtool" "$APP_BUNDLE/Contents/MacOS/arxtool"
fi
if [[ -e "$BUILD_DIR/arxunpak" ]]; then
  cp -R "$BUILD_DIR/arxunpak" "$APP_BUNDLE/Contents/MacOS/arxunpak"
fi

cp -R "$REPO_ROOT/data/core" "$APP_BUNDLE/Contents/Resources/data/core"
cp "$REPO_ROOT/LICENSE" "$REPO_ROOT/COPYING" "$REPO_ROOT/AUTHORS" "$REPO_ROOT/README.md" "$APP_BUNDLE/Contents/Resources/"

if [[ "$LINK_REMASTER" -eq 1 && -d "$REPO_ROOT/mods/remaster" ]]; then
  mkdir -p "$APP_BUNDLE/Contents/Resources/mods"
  ln -s "../../../../../mods/remaster" "$APP_BUNDLE/Contents/Resources/mods/remaster"
fi

# Generate macOS .icns from SVG via QuickLook/qlmanage + iconutil when available
ICONSET_DIR="$BUILD_DIR/ArxReborn.iconset"
rm -rf "$ICONSET_DIR"
if command -v qlmanage >/dev/null 2>&1 && command -v sips >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
  mkdir -p "$ICONSET_DIR"
  if qlmanage -t -s 1024 -o "$BUILD_DIR" "$REPO_ROOT/data/icons/arx-libertatis.svg" >/dev/null 2>&1; then
    BASE_PNG="$BUILD_DIR/arx-libertatis.svg.png"
    if [[ -f "$BASE_PNG" ]]; then
      for sz in 16 32 128 256 512; do
        sips -z "$sz" "$sz" "$BASE_PNG" --out "$ICONSET_DIR/icon_${sz}x${sz}.png" >/dev/null 2>&1 || true
        sz2=$((sz * 2))
        sips -z "$sz2" "$sz2" "$BASE_PNG" --out "$ICONSET_DIR/icon_${sz}x${sz}@2x.png" >/dev/null 2>&1 || true
      done
      iconutil -c icns "$ICONSET_DIR" -o "$APP_BUNDLE/Contents/Resources/ArxReborn.icns" >/dev/null 2>&1 || true
    fi
  fi
fi

APP_SHORT_VERSION="$(head -n 1 "$REPO_ROOT/VERSION" | awk '{print $NF}')"
APP_BUNDLE_VERSION="$(echo "$APP_SHORT_VERSION" | sed -E 's/[^0-9.].*$//' ).0"

cat > "$APP_BUNDLE/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key>
  <string>en</string>
  <key>CFBundleDisplayName</key>
  <string>Arx Reborn</string>
  <key>CFBundleExecutable</key>
  <string>arx</string>
  <key>CFBundleIconFile</key>
  <string>ArxReborn</string>
  <key>CFBundleIdentifier</key>
  <string>org.arxreborn.arx</string>
  <key>CFBundleInfoDictionaryVersion</key>
  <string>6.0</string>
  <key>CFBundleName</key>
  <string>Arx Reborn</string>
  <key>CFBundlePackageType</key>
  <string>APPL</string>
  <key>CFBundleShortVersionString</key>
  <string>${APP_SHORT_VERSION}</string>
  <key>CFBundleVersion</key>
  <string>${APP_BUNDLE_VERSION}</string>
  <key>LSApplicationCategoryType</key>
  <string>public.app-category.role-playing-games</string>
  <key>LSMinimumSystemVersion</key>
  <string>13.0</string>
  <key>NSHighResolutionCapable</key>
  <true/>
</dict>
</plist>
PLIST

if command -v codesign >/dev/null 2>&1; then
  # Bundle all non-system dylibs (SDL3, FreeType, OpenAL Soft, libepoxy, etc.) into Contents/Frameworks
  # so Arx Reborn.app runs standalone on any Apple Silicon Mac without Homebrew installed.
  FRAMEWORKS_DIR="$APP_BUNDLE/Contents/Frameworks"
  mkdir -p "$FRAMEWORKS_DIR"
  python3 - "$APP_BUNDLE/Contents/MacOS/arx" "$APP_BUNDLE/Contents/MacOS/arxtool" "$APP_BUNDLE/Contents/MacOS/arxunpak" "$FRAMEWORKS_DIR" <<'PY'
import os, shutil, subprocess, sys

targets = [p for p in sys.argv[1:-1] if os.path.isfile(p) and not os.path.islink(p)]
fw_dir = sys.argv[-1]

def list_deps(binary):
    out = subprocess.check_output(["otool", "-L", binary], text=True)
    deps = []
    for line in out.splitlines()[1:]:
        line = line.strip()
        if not line:
            continue
        dep = line.split(" (", 1)[0]
        if dep.startswith("/usr/lib/") or dep.startswith("/System/") or dep.startswith("@"):
            continue
        deps.append(dep)
    return deps

queue = list(targets)
copied = {}  # basename -> dest_path
processed = set()

while queue:
    cur = queue.pop(0)
    if cur in processed:
        continue
    processed.add(cur)
    is_fw = os.path.dirname(os.path.abspath(cur)) == os.path.abspath(fw_dir)
    for dep in list_deps(cur):
        real_dep = os.path.realpath(dep)
        if not os.path.isfile(real_dep):
            continue
        base = os.path.basename(dep)
        dest = os.path.join(fw_dir, base)
        if base not in copied:
            shutil.copy2(real_dep, dest)
            os.chmod(dest, 0o755)
            subprocess.check_call(["install_name_tool", "-id", f"@loader_path/{base}", dest])
            copied[base] = dest
            queue.append(dest)
        new_ref = f"@loader_path/{base}" if is_fw else f"@executable_path/../Frameworks/{base}"
        subprocess.check_call(["install_name_tool", "-change", dep, new_ref, cur])

# Verify zero external Homebrew/local references remain in main binary
leftover = list_deps(targets[0])
if leftover:
    raise SystemExit(f"ERROR: external dylibs still referenced by arx: {leftover}")
print(f"[arx-reborn] Bundled {len(copied)} standalone frameworks into Contents/Frameworks")
PY
  codesign --force --deep --sign - "$APP_BUNDLE" >/dev/null 2>&1 || true
fi

echo "[arx-reborn] Packaged Release bundle: $APP_BUNDLE"
