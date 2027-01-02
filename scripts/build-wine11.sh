#!/usr/bin/env bash
# Build the Wine 11 PE + unixlib WineASIO and stage it under dist/lib/wine.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
WINE_PREFIX=${WINE_PREFIX:-}
if [ -z "$WINE_PREFIX" ]; then
    for d in /opt/wine-stable /opt/wine-devel /opt/wine-staging /opt/deepin-wine11-stable /usr; do
        if [ -x "$d/bin/winebuild" ] || [ -x "$d/bin/wine" ]; then
            WINE_PREFIX=$d
            break
        fi
    done
fi
if [ -z "$WINE_PREFIX" ] && command -v winebuild >/dev/null 2>&1; then
    WINE_PREFIX=$(dirname "$(dirname "$(command -v winebuild)")")
fi
if [ -z "$WINE_PREFIX" ] && command -v wine >/dev/null 2>&1; then
    WINE_PREFIX=$(dirname "$(dirname "$(command -v wine)")")
fi
if [ -z "$WINE_PREFIX" ]; then
    echo "ERROR: Wine installation not found; set WINE_PREFIX." >&2
    exit 1
fi
WINE_SDK_INCLUDE=${WINE_SDK_INCLUDE:-}

if [ -z "$WINE_SDK_INCLUDE" ]; then
    for d in \
        "$WINE_PREFIX/include" \
        /usr/include/wine \
        /usr/local/include/wine \
        /opt/wine-stable/include \
        /opt/wine-devel/include
    do
        if [ -f "$d/ntstatus.h" ] && [ -f "$d/wine/unixlib.h" ]; then
            WINE_SDK_INCLUDE=$d
            break
        fi
    done
fi

if [ -z "$WINE_SDK_INCLUDE" ]; then
    echo "ERROR: Wine SDK headers not found." >&2
    echo "Set WINE_SDK_INCLUDE to a directory containing ntstatus.h and wine/unixlib.h." >&2
    exit 1
fi

if [ ! -x "$WINE_PREFIX/bin/winebuild" ] && ! command -v winebuild >/dev/null 2>&1; then
    echo "ERROR: winebuild not found (looked in $WINE_PREFIX/bin and PATH)." >&2
    exit 1
fi

export PATH="$WINE_PREFIX/bin:$PATH"

make -C "$ROOT" -f Makefile.wine11 64 \
    WINE_PREFIX="$WINE_PREFIX" \
    EXTRA_UNIX_CFLAGS="-I$WINE_SDK_INCLUDE"

mkdir -p "$ROOT/dist/lib/wine/x86_64-windows" "$ROOT/dist/lib/wine/x86_64-unix"
cp -f "$ROOT/build_wine11/wineasio64.dll" "$ROOT/dist/lib/wine/x86_64-windows/"
cp -f "$ROOT/build_wine11/wineasio64.so" "$ROOT/dist/lib/wine/x86_64-unix/"

make -C "$ROOT" -f Makefile.wine11 32 \
    WINE_PREFIX="$WINE_PREFIX" \
    EXTRA_UNIX_CFLAGS="-I$WINE_SDK_INCLUDE"
mkdir -p "$ROOT/dist/lib/wine/i386-windows"
cp -f "$ROOT/build_wine11/wineasio.dll" "$ROOT/dist/lib/wine/i386-windows/"
cp -f "$ROOT/build_wine11/wineasio.so" "$ROOT/dist/lib/wine/x86_64-unix/"

echo
echo "Staged:"
ls -l "$ROOT/dist/lib/wine/x86_64-windows/wineasio64.dll" \
      "$ROOT/dist/lib/wine/x86_64-unix/wineasio64.so" \
      "$ROOT/dist/lib/wine/i386-windows/wineasio.dll" \
      "$ROOT/dist/lib/wine/x86_64-unix/wineasio.so"
sha256sum "$ROOT/dist/lib/wine/x86_64-windows/wineasio64.dll" \
          "$ROOT/dist/lib/wine/x86_64-unix/wineasio64.so" \
          "$ROOT/dist/lib/wine/i386-windows/wineasio.dll" \
          "$ROOT/dist/lib/wine/x86_64-unix/wineasio.so"
