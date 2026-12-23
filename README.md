# WineASIO ALSA Exclusive

A standalone WineASIO fork with a **direct ALSA hardware backend** for Wine 11's PE + unixlib architecture.

The Windows ASIO side stays in `wineasio64.dll`; the Unix side opens an ALSA `hw:` device directly with `snd_pcm_open()`. There is no JACK server and no PipeWire-JACK server in the audio path. `SetSampleRate()` reconfigures ALSA `hw_params`, and an optional `pw-reserve` helper asks PipeWire/WirePlumber to release the card while ASIO owns it.

This repository is a clean extraction of the Wine 11 PE/unixlib work maintained in `giang17/wineasio` v1.6.3 (itself based on WineASIO). It removes the JACK/PipeWire-JACK backend from the standalone build.

## Audio path

```text
Foobar2000 / ASIO host
  -> foo_out_asio
  -> wineasio64.dll (PE ASIO COM)
  -> wineasio64.so (Wine unixlib)
  -> snd_pcm_open("hw:CARD=...,DEV=0")
  -> ALSA hardware
```

`pw-reserve` is a device-reservation helper only. It never carries or processes audio samples.

## Current reference configuration

The ASIO device table in `asio_pe.c` is configured for this reference workstation:

| ASIO name | CLSID | Target |
|---|---|---|
| `WineASIO` | `{48D0C522-BFCC-45CC-8B84-17F25F33E6E8}` | System default sink (mapped to its ALSA card when it has one) |
| `WineASIO XMOS` | `{81CDD6CE-CFEA-4EEA-B6F1-88FC0CECCE02}` | `hw:CARD=X20,DEV=0` |
| `WineASIO Behringer` | `{8F2F1492-C427-4D04-BD21-22F2088E1268}` | `hw:CARD=CODEC,DEV=0` |

Edit the `wineasio_devices[]` table in `asio_pe.c` to match other cards. Generic card enumeration is proposed in [docs/UPSTREAM_RFC.md](docs/UPSTREAM_RFC.md) and is outside the scope of this reference implementation.

## Verified behavior

- XMOS USB Audio 2.0: `S32_LE`, `44100` and `192000` verified; ALSA `hw_params` shows the requested rate and the stream runs.
- PCM2902 / Behringer: `S16_LE`, `48000` verified; `CanSampleRate(192000)` and `SetSampleRate(192000)` return `ASE_NoClock`.
- Stop -> SetSampleRate -> Start cycles across `44100/192000/44100/48000` complete with a measured 0 ms Start call.
- While an ASIO stream owns a card, `org.freedesktop.ReserveDevice1.AudioN` is held by `pw-reserve` and the card disappears from PipeWire; on driver exit WirePlumber reacquires it and the card reappears.
- Default sink mapping reads `pactl get-default-sink` and `pactl list sinks`. A default device with no `alsa.card` (for example Bluetooth) falls back to the ALSA `default` device, which is shared.

## Limitations

- Stereo playback only (`2` outputs, `0` inputs).
- Fixed ALSA period size `256` frames, `4` periods (`1024` frame buffer).
- ASIO sample type is `Int32LSB`; the Unix side copies int32 directly to `S32_LE` for XMOS and shifts int32 to `S16_LE` for the PCM2902. There is no resampling.
- Linux x86_64 Wine 11 PE-only/WoW64 layout is the tested target.
- `pw-reserve` is optional at build time. When it is absent, direct `hw:` access still works if PipeWire/WirePlumber has released the card; otherwise open fails with `EBUSY`.

## Build

Requirements:

- Wine 11 installation with `winebuild`
- Wine SDK headers containing `ntstatus.h` and `wine/unixlib.h`
- `x86_64-w64-mingw32-gcc`, `gcc`
- `libasound2-dev` (ALSA headers and `libasound`)
- Optional: `pw-reserve`, `pactl` (PipeWire utilities)

```sh
export WINE_PREFIX=/opt/deepin-wine11-stable
export WINE_SDK_INCLUDE=/path/to/wine-sdk-headers
bash scripts/build-wine11.sh
```

The build stages:

```text
dist/lib/wine/x86_64-windows/wineasio64.dll
dist/lib/wine/x86_64-unix/wineasio64.so
```

Register into a prefix:

```sh
WINEPREFIX=/path/to/prefix bash scripts/register-wineasio.sh
```

Run an application with the staged loader path:

```sh
export WINEPREFIX=/path/to/prefix
export WINEDLLPATH="$PWD/dist/lib/wine"
```

Select the standard ASIO output plugin in the host and choose `WineASIO XMOS` or `WineASIO Behringer` for direct hardware access.

## Test

```sh
x86_64-w64-mingw32-gcc -O2 -o tests/alsa_playback_test.exe \
  tests/alsa_playback_test.c -lole32 -luuid

WINEPREFIX=/path/to/prefix \
WINEDLLPATH="$PWD/dist/lib/wine" \
WINEDEBUG=-all \
wine tests/alsa_playback_test.exe xmos 44100 2000
```

The test tone is intentionally -30 dBFS. Keep test output attenuated. Arguments:

```text
alsa_playback_test.exe [default|xmos|behringer] [rate] [milliseconds] [switch]
```

`switch` runs the `Stop -> SetSampleRate -> Start` sequence across several rates.

## License

The WineASIO library is LGPL-2.1; the original GUI license is included as `COPYING.GUI` (GPL-2.0). See `COPYING.LIB`.

## Upstream discussion

The rationale, proposed integration points, and open questions for the WineASIO maintainers are in [docs/UPSTREAM_RFC.md](docs/UPSTREAM_RFC.md).
