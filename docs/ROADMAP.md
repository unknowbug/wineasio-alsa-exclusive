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
- 32-bit PE build compiles; runtime validation still pending.

## Pending — system scheduling and power

- Evaluate `/dev/cpu_dma_latency` (PM QoS) as an alternative to cpuidle disable.
- Test global USB autosuspend / per-device delay; current devices already
  `power/control=on`.
- `threadirqs` stays a documented kernel boot parameter (not set by WineASIO);
  when it is enabled, `wineasio-admin set-irq-thread-priority PRIO` (also
  exposed on the root-only control-panel page and `wineasio-ctl`) sets the
  xHCI IRQ thread priority with `chrt`.
- Consider optional CPU affinity for the PE callback thread.
- Optional boot-time persistence is documented but not installed by default.
- Keep RT 80 unchanged during governor/C-state A/B.

## Pending — driver code

- Expose xrun/error state outside the Stop log line.
- Measure the optional mmap path against the RW path (same machine, same track).

## Pending — generality / features

- 32-bit ASIOhost runtime validation and deployment.
- Optional automatic hotplug registry refresh (udev helper; host restart still
  needed for ASIO enumeration).
- Default enumeration policy: USB-only now, `--all` option; slot limit 8.
- Capture support (Behringer has 48k capture; XMOS has playback only).
- Multichannel support (current hardware is 2ch; backend fixed to 2 outputs).
- DSD/DoP investigation (XMOS exposes S32_LE only; rate list has 176.4k but
  no 352.8k).
- Optional direct PipeWire metadata query instead of the state-file/mapping path.

## Pending — project / upstream

- Upstream issue/discussion pointing to `docs/UPSTREAM_RFC.md`.
- CI, packaging, and automated hardware-independent tests.
- Hardware-side experiments remain separate: USB isolation, linear supplies,
  FPGA/SRAM FIFO reclock; software only reduces interference.

## Resume rule

Do not change audio-path behavior while the listening trial is running. On
resume, change one tuning variable at a time and keep level-matched A/B notes.
