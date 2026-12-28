#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ARX_BIN="${ARX_BIN:-$REPO_DIR/build/arx}"
STEAM_DATA_DIR="${ARX_STEAM_DATA_DIR:-$HOME/Library/Application Support/Steam/steamapps/common/Arx Fatalis}"
USER_DIR="${ARX_USER_DIR:-$HOME/Library/Application Support/ArxReborn}"

if [ ! -x "$ARX_BIN" ]; then
  echo "Ошибка: бинарник не найден: $ARX_BIN" >&2
  echo "Сначала выполни сборку: cmake --build build" >&2
  exit 1
fi

if [ ! -f "$STEAM_DATA_DIR/data.pak" ]; then
  echo "Ошибка: не найден data.pak в $STEAM_DATA_DIR" >&2
  echo "Передай путь через переменную ARX_STEAM_DATA_DIR=/путь/к/Arx Fatalis" >&2
  exit 1
fi

mkdir -p "$USER_DIR"

DATA_ARGS=(
  --no-data-dir
  --data-dir="$REPO_DIR/data/core"
  --data-dir="$STEAM_DATA_DIR"
)

if [ -d "$REPO_DIR/mods/remaster" ]; then
  DATA_ARGS=(
    --no-data-dir
    --data-dir="$REPO_DIR/mods/remaster"
    --data-dir="$REPO_DIR/data/core"
    --data-dir="$STEAM_DATA_DIR"
  )
fi

exec "$ARX_BIN" \
  "${DATA_ARGS[@]}" \
  --user-dir="$USER_DIR" \
  --config-dir="$USER_DIR" \
  "$@"
