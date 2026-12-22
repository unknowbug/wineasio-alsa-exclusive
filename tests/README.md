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
wine alsa_playback_test.exe xmos 44100 2000
```

Arguments:

```text
alsa_playback_test.exe [default|xmos|behringer] [rate] [milliseconds] [switch]
```

- `default`: the standard `WineASIO` entry (system default sink)
- `xmos`: `WineASIO XMOS` (`hw:CARD=X20,DEV=0` in the reference table)
- `behringer`: `WineASIO Behringer` (`hw:CARD=CODEC,DEV=0` in the reference table)
- `switch`: `Stop -> SetSampleRate -> Start` across 44100, 192000, 44100, 48000

The device table is in `asio_pe.c`; adjust it for other hardware before running.
