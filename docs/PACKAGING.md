# Packaging

## Debian binary package

Build from a completed build tree (`scripts/build-wine11.sh` already ran, so
`dist/lib/wine/` contains the 64-bit and 32-bit outputs):

```sh
bash packaging/build-deb.sh
# -> packaging/out/wineasio-alsa-exclusive_<version>_amd64.deb
```

Environment:

| Variable | Default | Meaning |
|---|---|---|
| `VERSION` | `0.1.0+g<git short hash>` | Package version |
| `ARCH` | `amd64` | Debian Architecture field |
| `OUT_DIR` | `packaging/out` | output directory |
| `BUILD_DIR` | `packaging/build` | staging directory |

Package layout:

```text
/usr/lib/wineasio/tools/      wineasio-ctl, wineasio-panel, wineasio-admin,
                              wineasio_settings.py, wineasio-pmqos
/usr/lib/wineasio/scripts/    register-wineasio.sh, enumerate-alsa-devices.sh,
                              wineasio-btctl, wineasio-bluetooth-setup.sh,
                              wineasio-hotplug-watch, build-wine11.sh
/usr/lib/wineasio/dist/lib/wine/
    x86_64-windows/wineasio64.dll
    x86_64-unix/wineasio64.so
    x86_64-unix/wineasio.so        (WoW64 unix side for the 32-bit PE DLL)
    i386-windows/wineasio.dll
/usr/lib/wineasio/docs/       documentation
/usr/bin/wineasio-ctl         wrapper → /usr/lib/wineasio/tools/wineasio-ctl
/usr/bin/wineasio-panel       wrapper → /usr/lib/wineasio/tools/wineasio-panel
/usr/bin/wineasio-admin       wrapper → /usr/lib/wineasio/tools/wineasio-admin
/usr/bin/wineasio-register    wrapper → /usr/lib/wineasio/scripts/register-wineasio.sh
```

After installing the package, register the driver into a Wine prefix (as the
desktop user):

```sh
export WINEPREFIX=/path/to/prefix
wineasio-register
```

`register-wineasio.sh` copies the DLLs from `/usr/lib/wineasio/dist/lib/wine`,
installs the helper tools into `~/.config/wineasio/bin`, enumerates the ALSA
devices and registers the ASIO COM object. The driver searches
`/usr/lib/wineasio/tools/wineasio-ctl`, `.../tools/wineasio-panel` and
`.../scripts/wineasio-btctl` in addition to the per-user copies.

## Notes

- The package targets x86_64 Wine 11 (`wineasio64.dll` + `x86_64-unix/*.so`),
  with the 32-bit PE DLL in `i386-windows/` for WoW64.
- Depends: `libc6`, `libasound2`, `python3`; recommends `python3-gi`,
  `gir1.2-gtk-3.0`, `pipewire-bin`, `pkexec`, `wine64`.
- No systemd units are installed; optional tuning is re-applied at ASIO Start
  via `wineasio-ctl apply-tuning`.
