# WineASIO control panel and runtime settings

The control panel is a normal GTK3 desktop program (`wineasio-panel`) launched
from Foobar's ASIO **Control Panel** button or from the command line.  It does
not run inside the WineASIO DLL; the DLL only launches it.  This keeps system
privileges out of the ASIO host process.

## Components

- `tools/wineasio_settings.py` — shared settings loader/writer.
- `tools/wineasio-ctl` — CLI: `list`, `get`, `set`, `status`,
  `apply-bluetooth`.
- `tools/wineasio-panel` — GTK3 control panel.
- `tools/wineasio-admin` — narrow root helper for governor and
  `sched_rt_runtime_us`; called through `pkexec`.

`scripts/register-wineasio.sh` installs them under
`${XDG_CONFIG_HOME:-$HOME/.config}/wineasio/bin/`.

## Settings file

`~/.config/wineasio/settings.conf` is the single source of truth for the
driver's runtime settings.  It is read by the Unix backend at stream
initialization; a change applies on the next ASIO stream or Foobar restart.

```ini
period_frames=256
periods=4
rt_priority=80
bt_rate=44100
bt_idle_ms=2000
```

| Key | Range | Meaning |
|---|---|---|
| `period_frames` | 16..8192 | Preferred ALSA period size in frames for wired hw: devices and BlueALSA (BlueALSA may fall back to its 10 ms minimum, e.g. 441 frames at 44.1 kHz). |
| `periods` | 1..16 | Preferred ALSA buffer periods. |
| `rt_priority` | 0..99 | `SCHED_FIFO` priority for the audio thread; 0 disables RT. Requires `RLIMIT_RTPRIO` at least this high. |
| `bt_rate` | 44100 or 48000 | Fixed BlueALSA/ASIO endpoint rate. The setup script writes `--a2dp-force-audio-cd` for 44100. |
| `bt_idle_ms` | 0..60000 | Grace after Stop before BlueALSA hands the A2DP device back to WirePlumber. |

Environment variables `WINEASIO_BT_RATE` and `WINEASIO_BT_IDLE_MS` override the
corresponding settings for development.  The driver does no resampling; if a
source rate differs from the fixed Bluetooth endpoint rate, enable Foobar's
DSP resampler.

## Apply timing

- Buffer, RT priority, Bluetooth rate and grace: next ASIO stream / Foobar
  restart.
- CPU governor and `sched_rt_runtime_us`: immediate system changes.
- Bluetooth rate changes also require `wineasio-bluetooth-setup.sh enable`
  (the panel's **Apply Bluetooth rate** button does this; it reloads the
  BlueALSA drop-in and restarts WirePlumber/BlueALSA as needed).

## CLI examples

```sh
~/.config/wineasio/bin/wineasio-ctl list
~/.config/wineasio/bin/wineasio-ctl set period_frames 512
~/.config/wineasio/bin/wineasio-ctl set rt_priority 70
~/.config/wineasio/bin/wineasio-ctl set bt_rate 44100
~/.config/wineasio/bin/wineasio-ctl apply-bluetooth
~/.config/wineasio/bin/wineasio-ctl status
```

## System page

The CPU/system page reads the current governor and `sched_rt_runtime_us`.
Applying them uses `pkexec` to invoke `wineasio-admin`, which only exposes:

```text
governors
set-governor GOV
get-rt-throttle
set-rt-throttle US
```

The governor change is system-wide and should be verified by listening on the
specific machine; it is not a universal "performance is better" rule.
`sched_rt_runtime_us` is changed at runtime; persistence remains the job of
`/etc/sysctl.d/99-wineasio-rt.conf`.

## Current limitations

- BlueALSA's minimum period means the reported buffer size can be larger than
  the preferred value (441 at 44.1 kHz, 480 at 48 kHz).
- `WINEASIO_PREFERRED_BUFFERSIZE` is a legacy PE-side environment knob; the
  Unix backend uses `settings.conf` (`period_frames`/`periods`).
- The panel does not hot-reload a live ASIO stream; it reports that Foobar/ASIO
  must be restarted.
- `pkexec` needs a running polkit authentication agent.  Without one, use
  `wineasio-admin` directly as root for the same operations.
