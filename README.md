# WineASIO ALSA Exclusive

中文说明：[README.zh-CN.md](README.zh-CN.md)

A standalone WineASIO fork with a **direct ALSA hardware backend** for Wine 11's PE + unixlib architecture.

The Windows ASIO side stays in `wineasio64.dll`; the Unix side opens an ALSA `hw:` device directly with `snd_pcm_open()`. There is no JACK server and no PipeWire-JACK server in the audio path. `SetSampleRate()` reconfigures ALSA `hw_params`, and an optional `pw-reserve` helper asks PipeWire/WirePlumber to release the card while ASIO owns it.

This repository is a clean extraction of the Wine 11 PE/unixlib work maintained in [`giang17/wineasio`](https://github.com/giang17/wineasio) v1.6.3 (itself based on [WineASIO](https://github.com/wineasio/wineasio)). It removes the JACK/PipeWire-JACK backend from the standalone build.

## Project links

- This repository: [unknowbug/wineasio-alsa-exclusive](https://github.com/unknowbug/wineasio-alsa-exclusive)
- Active control panel documentation: [docs/CONTROL_PANEL.md](docs/CONTROL_PANEL.md)
- Bluetooth/BlueALSA documentation: [docs/BLUETOOTH.md](docs/BLUETOOTH.md)
- Upstream Wine 11 PE/unixlib work: [giang17/wineasio](https://github.com/giang17/wineasio)
- BlueALSA upstream: [arkq/bluez-alsa](https://github.com/arkq/bluez-alsa)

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

## Device discovery and configuration

`scripts/enumerate-alsa-devices.sh` enumerates ALSA playback devices from
`/proc/asound` (USB-Audio cards by default; `--all` for every card). It writes:

```text
HKLM\Software\WineASIO\Devices\<slot>
    Name         card/device name
    Description  friendly ASIO name
    Device       hw:CARD=...,DEV=...
```

`asio_pe.c` exposes eight fixed slot CLSIDs plus the standard `WineASIO`
entry. The stable `card:device -> slot` mapping is stored in
`${XDG_CONFIG_HOME:-$HOME/.config}/wineasio/slots.conf`, so a card keeps its
ASIO slot across unplug/replug. The registry ASIO key names are `WineASIO` and
`WineASIO 1` ... `WineASIO 8`; the displayed description contains the actual
card name.

The standard `WineASIO` entry follows the system default sink. The backend
reads the runtime default from `pactl`, then maps it through the
sink-to-ALSA map written by the enumeration script
(`pipewire-sink-map.conf`); WirePlumber's `default-nodes` state is used as a
fallback when `pactl` is unavailable. A `bluez_output.*` default sink is
mapped to its BlueALSA PCM (`bluealsa:DEV=<MAC>,PROFILE=a2dp`) instead of the
shared ALSA `default` PCM.

Bluetooth is an optional backend. `scripts/enumerate-alsa-devices.sh` also
adds paired A2DP-capable devices when `bluealsa-cli` and `bluetoothctl` are
present. With `WINEASIO_BLUETOOTH=1`, `scripts/register-wineasio.sh` installs
the `wineasio-btctl` helper and enables the reversible WirePlumber split
profile. See [docs/BLUETOOTH.md](docs/BLUETOOTH.md) for the route-A lifecycle,
grace period, permissions, measured provider-switch times, and limits.

## Control panel

`wineasio-panel` is a GTK3 desktop control panel; Foobar's ASIO **Control
Panel** button launches it. `wineasio-ctl` is the matching CLI. They edit
`~/.config/wineasio/settings.conf`, which controls preferred period frames,
periods, audio-thread RT priority and CPU affinity, Bluetooth fixed rate and
Bluetooth stop grace. The CPU/system page reads the current governor,
`sched_rt_runtime_us`, the USB-audio xHCI IRQ affinity, the cpuidle states and
the xHCI IRQ-thread priority on a root-only page (disabled unless the panel
runs as root), and applies changes through the narrow `pkexec`-run
`wineasio-admin` helper.
The configured IRQ affinity and C-state limit are also applied automatically
when an ASIO stream starts (no boot unit is installed). See
[docs/CONTROL_PANEL.md](docs/CONTROL_PANEL.md) and
[docs/SYSTEM_TUNING.md](docs/SYSTEM_TUNING.md).

After upgrading from an earlier build with the hardcoded `WineASIO XMOS` /
`WineASIO Behringer` keys, reselect the ASIO device once in the host. A newly
plugged card appears after re-running `scripts/register-wineasio.sh` and
restarting the host.

## Verified behavior

- XMOS USB Audio 2.0: `S32_LE`, `44100` and `192000` verified; ALSA `hw_params` shows the requested rate and the stream runs.
- PCM2902 / Behringer: `S16_LE`, `48000` verified; `CanSampleRate(192000)` and `SetSampleRate(192000)` return `ASE_NoClock`.
- Stop -> SetSampleRate -> Start cycles across `44100/192000/44100/48000` complete with a measured 0 ms Start call.
- The ALSA audio thread requests `SCHED_FIFO` priority 80 by default (`rt_priority` in `settings.conf`) when permitted and falls back to the inherited `nice` level; the PE callback thread stays nice -10. The audio buffer is mlcked and prefaulted; `snd_pcm_sw_params` uses `avail_min=period` and `start_threshold=buffer-period`; xrun counts are reported at Stop.
- While an ASIO stream owns a card, `org.freedesktop.ReserveDevice1.AudioN` is held by `pw-reserve` and the card disappears from PipeWire; on driver exit WirePlumber reacquires it and the card reappears.
- Dynamic registration: XMOS and the PCM2902 are discovered as slots 1 and 2; the ASIO registry keys are `WineASIO 1` and `WineASIO 2` with card-specific descriptions.
- Default sink mapping was verified from a WirePlumber `default-nodes` state file plus the generated sink map, with `pactl` absent from that path.
- Device loss sets `device_lost`; `Stop` closes the PCM and releases the reservation, and the next `Start` reopens and re-reserves the device. `GetErrorMessage` returns a concrete message for unavailable/hardware errors.
- BlueALSA Bluetooth (experimental): Shure BT2 verified as `S16_LE`, SBC; a second client gets `EBUSY`. The ASIO endpoint is fixed to `WINEASIO_BT_RATE` (default `44100`; the setup script writes `--a2dp-force-audio-cd`); the driver does no resampling, so Foobar's DSP resampler is required for other source rates. Stop/Start within the grace reuses the A2DP transport; a long idle or process exit returns the card to WirePlumber.

## Optional tuning: CPU governor

CPU frequency scaling is a **per-machine listening test**, not a correctness
rule. Keep the realtime scheduling settings unchanged while comparing
governors.

On the development machine (Ryzen 9 7845HX, XMOS USB Audio 2.0, and the
reference negative-feedback amplifier system), `powersave` was preferred over
`performance` after the realtime thread and `sw_params` changes. The higher
frequency/power state added a hard "digital" character; `powersave` kept the
same thread scheduling and gave a more natural balance. Treat this as one data
point.

Results can vary widely with CPU model, firmware/boost behavior, motherboard
and power delivery, USB controller, and possibly CPU clock generation or
oscillator behavior. Verify on your own system:

- Hold sample rate, sample format, output level, and listening level fixed.
- Compare governors over several tracks, including quiet passages and dense
  transients.
- Use level-matched blind A/B where possible; expectation and SPL differences
  are large.
- Change one variable at a time and record CPU model, kernel, governor, and
  sample rate.

Runtime commands:

```sh
# test powersave
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo powersave | sudo tee "$f" >/dev/null
done

# compare with performance
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo performance | sudo tee "$f" >/dev/null
done
```

The governor controls CPU frequency/voltage/power, not thread priority,
sampling rate, or sample data. Any audible difference belongs to the
power/noise/timing environment and needs to be judged on the specific system.
Trust your own ears first.

## Limitations

- Stereo playback only (`2` outputs, `0` inputs).
- Preferred ALSA period size is `256` frames and `4` periods by default; both are configurable in `settings.conf` (`period_frames`, `periods`). The backend falls back to the nearest device-supported values and reports the actual sizes to the ASIO host; BlueALSA has a 10 ms minimum period (441 frames at 44.1 kHz).
- ASIO sample type is `Int32LSB`; the Unix side converts int32 to the highest device-supported format in the order `S32_LE`, `S24_3LE`, `S24_LE`, `S16_LE`. There is no resampling, mixing, volume processing, or dither.
- Linux x86_64 Wine 11 PE-only/WoW64 layout is the tested target.
- `pw-reserve` is optional at build time. When it is absent, direct `hw:` access still works if PipeWire/WirePlumber has released the card; otherwise open fails with `EBUSY`.
- Newly plugged/unplugged cards require re-running the enumeration/registration script and restarting the host to refresh the ASIO device list. The active device itself is reopened on the next Start after a loss.
- On Wine 11.0, Foobar2000 can crash after a playback error because of Wine bug 59329 (`std::rethrow_exception`). Set `WINEDLLOVERRIDES="MSVCP140=n"` (the app-local native MSVCP140) or use a Wine build containing the fix.

## Build

Requirements:

- Wine 11 installation with `winebuild`
- Wine SDK headers containing `ntstatus.h` and `wine/unixlib.h`
- `x86_64-w64-mingw32-gcc`, `gcc`
- `libasound2-dev` (ALSA headers and `libasound`)
- Optional: `pw-reserve`, `pactl` (PipeWire utilities)

```sh
export WINE_PREFIX=/path/to/wine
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

The registration script runs `scripts/enumerate-alsa-devices.sh` before
`regsvr32`. Set `WINEASIO_ENUMERATE_ALL=1` to include non-USB ALSA cards.

Run an application with the staged loader path:

```sh
export WINEPREFIX=/path/to/prefix
export WINEDLLPATH="$PWD/dist/lib/wine"
```

Select the standard ASIO output plugin in the host and choose the entry whose
description shows the target card (for example `WineASIO Driver (XMOS USB Audio
2.0)`). The registry slot key is stable; the friendly description follows the
enumerated card.

## Test

```sh
x86_64-w64-mingw32-gcc -O2 -o tests/alsa_playback_test.exe \
  tests/alsa_playback_test.c -lole32 -luuid

WINEPREFIX=/path/to/prefix \
WINEDLLPATH="$PWD/dist/lib/wine" \
WINEDEBUG=-all \
wine tests/alsa_playback_test.exe default 44100 2000
```

The test tone is intentionally -30 dBFS. The RT scheduling path is active only when the process has RLIMIT_RTPRIO permission; otherwise it keeps the normal priority. See [docs/SYSTEM_TUNING.md](docs/SYSTEM_TUNING.md) for realtime limits, RT throttling, CPU/USB power, and IRQ guidance. Keep test output attenuated. `default` uses the standard WineASIO entry and works on any enumerated system; `xmos` and `behringer` are reference-machine aliases. Arguments:

```text
alsa_playback_test.exe [default|xmos|behringer] [rate] [milliseconds] [switch]
```

`switch` runs the `Stop -> SetSampleRate -> Start` sequence across several rates.

## License

The WineASIO library is LGPL-2.1; the original GUI license is included as `COPYING.GUI` (GPL-2.0). See `COPYING.LIB`.

## Upstream discussion

The rationale, proposed integration points, and open questions for the WineASIO maintainers are in [docs/UPSTREAM_RFC.md](docs/UPSTREAM_RFC.md).

[![](https://img.shields.io/badge/powered_by-dsh-4D6BFE?style=flat-square&logo=deepseek&logoColor=white)](https://github.com/deepseek-ai/deepseek-harness)
