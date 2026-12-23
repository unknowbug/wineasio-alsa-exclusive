#!/usr/bin/env bash
# Register the staged 64-bit WineASIO in a Wine prefix.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
WINEPREFIX=${WINEPREFIX:-${1:-}}
if [ -z "$WINEPREFIX" ]; then
    echo "Usage: WINEPREFIX=/path/to/prefix $0" >&2
    exit 2
fi

WINE_BIN=${WINE_BIN:-/opt/deepin-wine11-stable/bin/wine}
[ -x "$WINE_BIN" ] || WINE_BIN=$(command -v wine)

DLL="$ROOT/dist/lib/wine/x86_64-windows/wineasio64.dll"
SO="$ROOT/dist/lib/wine/x86_64-unix/wineasio64.so"
[ -f "$DLL" ] && [ -f "$SO" ] || {
    echo "ERROR: run scripts/build-wine11.sh first" >&2
    exit 1
}

SYSTEM32="$WINEPREFIX/drive_c/windows/system32"
[ -d "$SYSTEM32" ] || {
    echo "ERROR: $WINEPREFIX does not look like an initialized Wine prefix" >&2
    exit 1
}

if [ -f "$SYSTEM32/wineasio64.dll" ]; then
    cp -f "$SYSTEM32/wineasio64.dll" "$SYSTEM32/wineasio64.dll.bak-$(date +%Y%m%d-%H%M%S)"
fi
cp -f "$DLL" "$SYSTEM32/wineasio64.dll"

export WINEPREFIX
export WINEDLLPATH="$ROOT/dist/lib/wine"
export WINEDEBUG=-all
export WINE_BIN

if [ "${WINEASIO_ENUMERATE_ALL:-0}" = "1" ]; then
    "$ROOT/scripts/enumerate-alsa-devices.sh" --all
else
    "$ROOT/scripts/enumerate-alsa-devices.sh"
fi

"$WINE_BIN" regsvr32 /s wineasio64.dll
"$WINE_BIN" reg query 'HKLM\Software\ASIO\WineASIO'
