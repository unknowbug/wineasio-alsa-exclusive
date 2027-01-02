# WineASIO control panel and runtime settings

The control panel is a normal GTK3 desktop program (`wineasio-panel`) launched
from Foobar's ASIO **Control Panel** button or from the command line.  It does
not run inside the WineASIO DLL; the DLL only launches it.  This keeps system
privileges out of the ASIO host process.

## Components

- `tools/wineasio_settings.py` — shared settings loader/writer.
- `tools/wineasio-ctl` — CLI: `list`, `get`, `set`, `status`,
  `apply-bluetooth`, `irqs`, `set-irq-affinity`, `apply-irq`, `cstates`,
  `set-cstate-limit`, `apply-cstates`, `apply-tuning`.
- `tools/wineasio-panel` — GTK3 control panel.
- `tools/wineasio-admin` — narrow root helper for governor,
  `sched_rt_runtime_us` and USB-audio xHCI IRQ affinity; called through
  `pkexec` (read-only subcommands work as a normal user).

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
audio_cpu=-1
callback_cpu=-1
irq_cpus=
cstate_max_latency=-1
governor=
rt_throttle=-1
irq_thread_priority=-1
usb_keep_awake=0
cpu_dma_latency=-1
buffer_align=0
use_mmap=0
bt_rate=44100
bt_idle_ms=2000
```

| Key | Range | Meaning |
|---|---|---|
| `period_frames` | 16..8192 | Preferred ALSA period size in frames for wired hw: devices and BlueALSA (BlueALSA may fall back to its 10 ms minimum, e.g. 441 frames at 44.1 kHz). |
| `periods` | 1..16 | Preferred ALSA buffer periods. |
| `rt_priority` | 0..99 | `SCHED_FIFO` priority for the audio thread; 0 disables RT. Requires `RLIMIT_RTPRIO` at least this high. |
| `audio_cpu` | -1 or 0..N-1 | CPU the ALSA audio thread is pinned to; -1 = no affinity. Read at stream Init. |
| `callback_cpu` | -1 or 0..N-1 | CPU the ASIO callback (PE) thread is pinned to; -1 = no affinity. |
| `usb_keep_awake` | 0 or 1 | 1 = at ASIO Start set `power/control=on` for USB audio devices (via `wineasio-admin keep-usb-audio-awake`). |
| `cpu_dma_latency` | -1 or 0..1000000 | PM QoS `/dev/cpu_dma_latency` latency limit in µs; -1 = unmanaged. Applied by `apply-cpu-dma-latency` which starts a holder process (`wineasio-pmqos`, pid `/run/wineasio-cpu-dma-latency.pid`). |
| `irq_cpus` | CPU list, e.g. `0` or `0-3,8`; empty = unmanaged | CPU list applied to the xHCI IRQ(s) of USB audio-class devices via `wineasio-admin`. |
| `cstate_max_latency` | -1 or 0..1000000 | Disable every cpuidle state whose exit latency (µs) is above this value on all CPUs; -1 = no limit (applying it re-enables all states). Runtime only. |
| `governor` | governor name or empty | CPU governor value saved and re-applied by `apply-tuning` at ASIO Start (empty = unmanaged). |
| `rt_throttle` | -1 or 1000..1000000 | `sched_rt_runtime_us` value saved and re-applied at ASIO Start (-1 = unmanaged). |
| `irq_thread_priority` | -1 or 1..99 | `SCHED_FIFO` priority for the USB-audio xHCI IRQ thread (needs `threadirqs`); saved and re-applied at ASIO Start (-1 = unmanaged). |
| `buffer_align` | 0 or 64 | 0 = plain `calloc` staging buffer; 64 = 64-byte aligned `posix_memalign` buffer (size rounded up to a cache line). Read at stream Init. |
| `use_mmap` | 0 or 1 | 0 = RW interleaved `snd_pcm_writei` path; 1 = write directly into the ALSA mmap ring via `snd_pcm_mmap_begin/commit` (no staging copy). Falls back to RW if the device rejects mmap access. Read at stream Init. |
| `bt_rate` | 44100 or 48000 | Fixed BlueALSA/ASIO endpoint rate. The setup script writes `--a2dp-force-audio-cd` for 44100. |
| `bt_idle_ms` | 0..60000 | Grace after Stop before BlueALSA hands the A2DP device back to WirePlumber. |

Environment variables `WINEASIO_BT_RATE` and `WINEASIO_BT_IDLE_MS` override the
corresponding settings for development.  The driver does no resampling; if a
source rate differs from the fixed Bluetooth endpoint rate, enable Foobar's
DSP resampler.

## Apply timing

- Buffer, RT priority, `audio_cpu`, `buffer_align`, `use_mmap`, Bluetooth rate
  and grace: next ASIO stream / Foobar restart.
- CPU governor, `sched_rt_runtime_us`, IRQ-thread priority, IRQ affinity and
  C-state limit: immediate system changes when applied from the panel (after
  the value is saved to `settings.conf`). They are runtime only; the kernel
  resets them on reboot.
- All of them are re-applied automatically when an ASIO stream starts: the
  driver spawns `wineasio-ctl apply-tuning` detached before PCM setup. It
  reads `governor`, `rt_throttle`, `irq_thread_priority`, `irq_cpus` and
  `cstate_max_latency`, uses only `sudo -n` (never a prompt), skips
  empty/negative values, and appends results to
  `~/.config/wineasio/tuning.log`. No boot unit is installed.
- `apply-tuning` also writes the last result to
  `~/.config/wineasio/tuning-status.json`. If any step fails it shows a desktop
  notification via `notify-send` (best effort); `wineasio-ctl tuning-status`
  prints the last result and exits non-zero on failure; the panel shows the
  last status in its status page and raises a warning dialog at start when
  the last run had failed steps.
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
~/.config/wineasio/bin/wineasio-ctl irqs
~/.config/wineasio/bin/wineasio-ctl set-irq-affinity 0
~/.config/wineasio/bin/wineasio-ctl apply-irq
~/.config/wineasio/bin/wineasio-ctl cstates
~/.config/wineasio/bin/wineasio-ctl set-cstate-limit 20
~/.config/wineasio/bin/wineasio-ctl apply-cstates
~/.config/wineasio/bin/wineasio-ctl set buffer_align 64
~/.config/wineasio/bin/wineasio-ctl set use_mmap 1
~/.config/wineasio/bin/wineasio-ctl set governor powersave
~/.config/wineasio/bin/wineasio-ctl set rt_throttle 950000
~/.config/wineasio/bin/wineasio-ctl apply-tuning
~/.config/wineasio/bin/wineasio-ctl tuning-status
~/.config/wineasio/bin/wineasio-ctl stream-status
~/.config/wineasio/bin/wineasio-ctl set callback_cpu 3
~/.config/wineasio/bin/wineasio-ctl set usb_keep_awake 1
~/.config/wineasio/bin/wineasio-ctl set-cpu-dma-latency 10
~/.config/wineasio/bin/wineasio-ctl status
```

## System page (root only)

All root-requiring controls are grouped on the **CPU / 系统（需 root）** page:
CPU governor, `sched_rt_runtime_us`, USB-audio xHCI IRQ affinity,
`cstate_max_latency` and the xHCI IRQ-thread priority. The page is disabled
(greyed out) when the panel is not running as root; a notice says that root
(pkexec / sudo) is required and that changing system scheduling, IRQ affinity
or C-state limits may affect system stability. A button relaunches the panel
through `pkexec`; since pkexec drops `DISPLAY`/`XAUTHORITY` by default, the
launcher passes them (plus `WAYLAND_DISPLAY`, `XDG_RUNTIME_DIR`,
`DBUS_SESSION_BUS_ADDRESS`) through `/usr/bin/env`. Launch it as root explicitly
with `pkexec /usr/bin/env DISPLAY=$DISPLAY XAUTHORITY=$XAUTHORITY ~/.config/wineasio/bin/wineasio-panel`.
When running as root the settings file still resolves to the invoking desktop
user's `~/.config/wineasio` (via `PKEXEC_UID`/`SUDO_UID`).

Applying the controls runs `wineasio-admin`, which exposes:

```text
governors
set-governor GOV
get-rt-throttle
set-rt-throttle US
usb-audio-irqs
get-irq-affinity IRQ
set-irq-affinity IRQ CPUS
apply-usb-audio-irq CPUS
cstates
apply-cstates US
reset-cstates
irq-threads
set-irq-thread-priority PRIO
keep-usb-audio-awake
apply-cpu-dma-latency US
reset-cpu-dma-latency
```

`irq-threads` lists the kernel `irq/<N>-*` threads of the USB-audio xHCI
IRQ(s) (they exist only when the kernel was booted with `threadirqs`);
`set-irq-thread-priority PRIO` sets their `SCHED_FIFO` priority with `chrt`
(1..99). The boot parameter itself is documentation only, never set by
WineASIO.

The governor change is system-wide and should be verified by listening on the
specific machine; it is not a universal "performance is better" rule.
`sched_rt_runtime_us` is changed at runtime; persistence remains the job of
`/etc/sysctl.d/99-wineasio-rt.conf`.
`usb-audio-irqs` lists the xHCI IRQ(s) of USB audio-class devices as
`irq <pci> <affinity> <vendor:product>`; `apply-usb-audio-irq CPUS` writes the
CPU list to each of them. The **缓冲 / 调度** page also has the
`audio_cpu` spin button; the **CPU / 系统** page has the IRQ affinity entry and
the `cstate_max_latency` spin button. `apply-cstates US` disables, on every
CPU, the cpuidle states whose exit latency is above `US` microseconds;
`reset-cstates` re-enables all states; `cstates` lists name, latency and
disable flag.

## Current limitations

- BlueALSA's minimum period means the reported buffer size can be larger than
  the preferred value (441 at 44.1 kHz, 480 at 48 kHz).
- `WINEASIO_PREFERRED_BUFFERSIZE` is a legacy PE-side environment knob; the
  Unix backend uses `settings.conf` (`period_frames`/`periods`).
- The panel does not hot-reload a live ASIO stream; it reports that Foobar/ASIO
  must be restarted.
- `pkexec` needs a running polkit authentication agent.  Without one, use
  `wineasio-admin` directly as root for the same operations.
