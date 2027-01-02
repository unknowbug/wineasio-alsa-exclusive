#!/usr/bin/env bash
# Build a Debian binary package (.deb) for wineasio-alsa-exclusive from dist/.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
PKG=wineasio-alsa-exclusive
ARCH=${ARCH:-amd64}
OUT=${OUT_DIR:-$ROOT/packaging/out}
BUILD=${BUILD_DIR:-$ROOT/packaging/build}

if [ -z "${VERSION:-}" ]; then
    VERSION="0.1.0"
    if git -C "$ROOT" rev-parse --short HEAD >/dev/null 2>&1; then
        VERSION="0.1.0+g$(git -C "$ROOT" rev-parse --short HEAD)"
    fi
fi

for f in dist/lib/wine/x86_64-windows/wineasio64.dll \
         dist/lib/wine/x86_64-unix/wineasio64.so \
         dist/lib/wine/i386-windows/wineasio.dll \
         dist/lib/wine/x86_64-unix/wineasio.so; do
    if [ ! -f "$ROOT/$f" ]; then
        echo "missing $f — run scripts/build-wine11.sh first" >&2
        exit 1
    fi
done

STAGE="$BUILD/${PKG}_${VERSION}_${ARCH}"
rm -rf "$STAGE"
mkdir -p "$STAGE/DEBIAN" "$STAGE/usr/lib/wineasio" "$STAGE/usr/bin"

LIB="$STAGE/usr/lib/wineasio"
cp -a "$ROOT/dist/lib/wine" "$LIB/dist-lib-tmp"
mkdir -p "$LIB/dist/lib"
mv "$LIB/dist-lib-tmp" "$LIB/dist/lib/wine"
cp -a "$ROOT/scripts" "$LIB/scripts"
cp -a "$ROOT/tools" "$LIB/tools"
cp -a "$ROOT/docs" "$LIB/docs"
cp -a "$ROOT/README.md" "$ROOT/README.zh-CN.md" "$ROOT/COPYING.LIB" "$ROOT/COPYING.GUI" "$LIB/"
find "$LIB" -name '__pycache__' -type d -prune -exec rm -rf {} +
find "$LIB" -name '*.pyc' -delete

for tool in wineasio-ctl wineasio-panel wineasio-admin; do
    cat > "$STAGE/usr/bin/$tool" <<WRAP
#!/bin/sh
exec /usr/lib/wineasio/tools/$tool "\$@"
WRAP
    chmod 0755 "$STAGE/usr/bin/$tool"
done
cat > "$STAGE/usr/bin/wineasio-register" <<'WRAP'
#!/bin/sh
exec /usr/lib/wineasio/scripts/register-wineasio.sh "$@"
WRAP
chmod 0755 "$STAGE/usr/bin/wineasio-register"

INSTALLED_SIZE=$(du -sk "$STAGE/usr" | cut -f1)
cat > "$STAGE/DEBIAN/control" <<CTRL
Package: $PKG
Version: $VERSION
Section: sound
Priority: optional
Architecture: $ARCH
Installed-Size: $INSTALLED_SIZE
Depends: libc6 (>= 2.34), libasound2, python3
Recommends: python3-gi, gir1.2-gtk-3.0, pipewire-bin, pkexec, wine64
Maintainer: unknowbug <unknowbug@users.noreply.github.com>
Homepage: https://github.com/unknowbug/wineasio-alsa-exclusive
Description: WineASIO fork with a direct ALSA hw: backend for Wine 11
 A standalone WineASIO build for Wine 11 PE/unixlib that opens ALSA hw:
 devices directly (no JACK, no PipeWire-JACK), with optional BlueALSA
 Bluetooth, runtime settings, a GTK control panel and a CLI.
CTRL

mkdir -p "$OUT"
dpkg-deb --root-owner-group --build "$STAGE" "$OUT/${PKG}_${VERSION}_${ARCH}.deb"
echo
echo "built: $OUT/${PKG}_${VERSION}_${ARCH}.deb"
dpkg-deb -I "$OUT/${PKG}_${VERSION}_${ARCH}.deb" | head -20
