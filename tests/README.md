# ALSA playback test host

`alsa_playback_test.c` is a minimal ASIO host for the direct ALSA backend.

It creates the selected WineASIO COM object, queries channels and buffer size, creates two stereo output buffers, starts playback, and counts `bufferSwitch` callbacks. The generated tone is fixed at **-30 dBFS**; keep all hardware tests attenuated.

## Build

```sh
x86_64-w64-mingw32-gcc -O2 -o alsa_playback_test.exe \
  alsa_playback_test.c -lole32 -luuid
```

## Run

```sh
WINEPREFIX=/path/to/prefix \
WINEDLLPATH=/path/to/repo/dist/lib/wine \
WINEDEBUG=-all \
wine alsa_playback_test.exe default 48000 2000
```

Arguments:

```text
alsa_playback_test.exe [default|xmos|behringer] [rate] [milliseconds] [switch]
```

- `default`: the standard `WineASIO` entry (works on any enumerated system)
- `xmos`: the XMOS slot CLSID (reference-machine alias; slot 1 on the reference machine)
- `behringer`: the Behringer slot CLSID (reference-machine alias; slot 2 on the reference machine)
- `switch`: `Stop -> SetSampleRate -> Start` across 44100, 192000, 44100, 48000

Device slots are enumerated by `scripts/enumerate-alsa-devices.sh` and stored under `HKLM\Software\WineASIO\Devices`; the test host addresses the fixed slot CLSIDs directly.
