#!/usr/bin/env bash
# Register the staged 64-bit WineASIO in a Wine prefix.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
WINEPREFIX=${WINEPREFIX:-${1:-}}
if [ -z "$WINEPREFIX" ]; then
    echo "Usage: WINEPREFIX=/path/to/prefix $0" >&2
    exit 2
fi

if [ -z "${WINE_BIN:-}" ]; then
    if command -v wine >/dev/null 2>&1; then
        WINE_BIN=$(command -v wine)
    else
        for d in /opt/wine-stable /opt/wine-devel /opt/deepin-wine11-stable /usr; do
            if [ -x "$d/bin/wine" ]; then
                WINE_BIN=$d/bin/wine
                break
            fi
        done
    fi
fi
if [ -z "${WINE_BIN:-}" ] || [ ! -x "$WINE_BIN" ]; then
    echo "ERROR: wine executable not found; set WINE_BIN." >&2
    exit 1
fi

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

CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/wineasio"
mkdir -p "$CONFIG_DIR/bin"
install -m 0755 "$ROOT/scripts/wineasio-btctl" "$CONFIG_DIR/bin/wineasio-btctl"
install -m 0755 "$ROOT/scripts/wineasio-bluetooth-setup.sh" "$CONFIG_DIR/bin/wineasio-bluetooth-setup.sh"
install -m 0755 "$ROOT/tools/wineasio-ctl" "$CONFIG_DIR/bin/wineasio-ctl"
install -m 0755 "$ROOT/tools/wineasio-panel" "$CONFIG_DIR/bin/wineasio-panel"
install -m 0755 "$ROOT/tools/wineasio-admin" "$CONFIG_DIR/bin/wineasio-admin"
install -m 0755 "$ROOT/tools/wineasio-pmqos" "$CONFIG_DIR/bin/wineasio-pmqos"
install -m 0644 "$ROOT/tools/wineasio_settings.py" "$CONFIG_DIR/bin/wineasio_settings.py"
install -m 0755 "$ROOT/scripts/wineasio-hotplug-watch" "$CONFIG_DIR/bin/wineasio-hotplug-watch"
printf '%s\n' "$WINEPREFIX" > "$CONFIG_DIR/prefix"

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

DLL32="$ROOT/dist/lib/wine/i386-windows/wineasio.dll"
SYSWOW64="$WINEPREFIX/drive_c/windows/syswow64"
if [ -f "$DLL32" ] && [ -d "$SYSWOW64" ]; then
    cp -f "$DLL32" "$SYSWOW64/wineasio.dll"
    "$WINE_BIN" regsvr32 /s 'C:\windows\syswow64\wineasio.dll'
    "$WINE_BIN" reg query 'HKLM\Software\ASIO\WineASIO'
fi

if [ "${WINEASIO_BLUETOOTH:-0}" = "1" ]; then
    "$CONFIG_DIR/bin/wineasio-bluetooth-setup.sh" enable
fi
