# Roadmap / paused work

Status: paused for several days of listening on the current build. Continue
after user feedback. Quality policy stays: direct ALSA `hw`, no resampling,
no mixing, no volume processing, no dither; unsupported rates return
`ASE_NoClock`.

## Already in place

- Wine 11 PE + unixlib direct ALSA backend, Int32LSB ASIO path.
- Dynamic ALSA device enumeration, stable slot map, registry configuration.
- WirePlumber default-nodes/default-sink mapping with `pactl` fallback.
- Optional `pw-reserve` exclusive hardware reservation.
- Device-loss detection and reopen/reserve on the next `Start`.
- Preferred 256-frame / 4-period buffering with device-constraint fallback.
- Format negotiation: `S32_LE`, `S24_3LE`, `S24_LE`, `S16_LE`.
- ALSA audio thread `SCHED_FIFO 80`, mlock/prefault, `sw_params`, xrun count.
- RT throttle 950000; CPU governor documented as a per-machine listening test.
- Runtime settings (`settings.conf` / control panel): `period_frames`,
  `periods`, `rt_priority`, `audio_cpu`, Bluetooth rate and grace.
- Optional ALSA audio-thread CPU affinity (`audio_cpu`, `sched_setaffinity`).
- USB audio xHCI IRQ discovery and affinity (`wineasio-admin` / `wineasio-ctl`
  / control panel): `irq_cpus`, `apply-usb-audio-irq`; validated on the
  reference machine (IRQ count moved to the pinned CPU).
- C-state latency limit (`cstate_max_latency`, `apply-cstates` /
  `reset-cstates`): per-CPU cpuidle state disable by exit latency; validated
  on the reference machine (`cstate_max_latency=20` disables C3 at 350 µs,
  keeps C1/C2).
- Automatic apply of `governor`, `rt_throttle`, `irq_thread_priority`,
  `irq_cpus` and `cstate_max_latency` when an ASIO stream starts (driver
  spawns `wineasio-ctl apply-tuning` detached before PCM setup, `sudo -n`
  only); tuned settings are applied per playback session, no boot unit.
  Result is stored in `tuning-status.json`, failures notify via `notify-send`
  and surface in `wineasio-ctl tuning-status` and the control panel.
- Optional 64-byte aligned `alsa_buf` (`buffer_align=64`, `posix_memalign`, size
  rounded up to a cache line; default 0 = plain calloc).
- Optional ALSA mmap write path (`use_mmap=1`, `snd_pcm_mmap_begin/commit`
  directly into the mapped ring, no staging copy; falls back to RW if the
  device rejects mmap access). Default 0 = `snd_pcm_writei`.
- Stream status file (`stream-status.conf`) written at Stop: rate, format,
  period, buffer, xruns, mode, device; `wineasio-ctl stream-status` and the
  panel status page display it.
- Optional ASIO callback-thread CPU affinity (`callback_cpu`).
- Optional USB keep-awake (`usb_keep_awake`, `wineasio-admin
  keep-usb-audio-awake`) applied at ASIO Start.
- Optional PM QoS `/dev/cpu_dma_latency` (`cpu_dma_latency`, holder process
  `wineasio-pmqos`, `apply-cpu-dma-latency` / `reset-cpu-dma-latency`).
- Configurable slot limit (`WINEASIO_MAX_SLOTS`, default 8) and hotplug
  watcher (`scripts/wineasio-hotplug-watch`).
- 32-bit PE (i386-windows/wineasio.dll, WoW64 x86_64-unix/wineasio.so) builds; runtime validated with a 32-bit test host (thiscall ASIO vtable, stdcall IUnknown; 48 kHz playback, callbacks=285). Device registry is written to both 64-bit and 32-bit (Wow6432Node) views by enumerate-alsa-devices.sh.

## Pending — system scheduling and power

- `threadirqs` stays a documented kernel boot parameter (not set by WineASIO).
- Optional boot-time persistence is documented but not installed by default.
- Measure the optional mmap path against the RW path: 48 kHz / 256 frames /
  3 s test host on the reference machine showed no xrun and CPU within noise
  (user+sys 0.09-0.11 s both paths); needs a longer listening/CI run.

## Pending — driver code

- Expose xrun/error state outside the Stop log line.
- Measure the optional mmap path against the RW path (same machine, same track).

## Pending — generality / features

- 32-bit ASIOhost runtime validation and deployment.
- Hotplug watcher (`scripts/wineasio-hotplug-watch`) polls /proc/asound/cards and re-runs enumeration; a udev rule/systemd user unit is not installed by default.
- Enumeration: USB-only default, `--all` option, slot limit `WINEASIO_MAX_SLOTS` (1..64, default 8).
- Capture / multichannel / DSD-DoP: not implemented. The backend opens a playback PCM only (num_inputs = 0) and is fixed to 2 channels; the PCM2902 has capture, XMOS playback only; XMOS exposes S32_LE only (176.4k, no 352.8k for DoP). These need separate stream design work.
- Default-sink resolution now asks PipeWire metadata first (`pw-metadata -n default`, `default.audio.sink` / `default.configured.audio.sink`), then falls back to `pactl` and the WirePlumber state file.

## Pending — project / upstream

- Upstream issue/discussion pointing to `docs/UPSTREAM_RFC.md`.
- CI: `.github/workflows/ci.yml` runs the settings unit test, Python syntax checks and bash `-n` checks; packaging and upstream issue still pending.
- Hardware-side experiments remain separate: USB isolation, linear supplies,
  FPGA/SRAM FIFO reclock; software only reduces interference.

## Resume rule

Do not change audio-path behavior while the listening trial is running. On
resume, change one tuning variable at a time and keep level-matched A/B notes.
