# Upstream issue (posted)

Posted: https://github.com/giang17/wineasio/issues/8

Title: Wine 11 PE/unixlib WineASIO: direct ALSA hw backend and optional system tuning options

Body:

We maintain a standalone fork (wineasio-alsa-exclusive) of the Wine 11 PE/unixlib
work from giang17/wineasio v1.6.3.  It keeps the PE ASIO side in wineasio64.dll and
implements the Unix side as a direct ALSA `hw:` backend (no JACK, no PipeWire-JACK).

Points that may be useful upstream:

- Direct hw: backend: `snd_pcm_open("hw:...")`, `SetSampleRate` reconfigures hw_params,
  no resampling/mixing/volume/dither; unsupported rates return `ASE_NoClock`.
- Lazy BlueALSA acquire: `Init` is side-effect free; the Bluetooth acquire/open is
  deferred to SetSampleRate/Start so ASIO enumeration never blocks.
- Runtime settings (settings.conf) with a control panel and CLI (`wineasio-ctl`,
  `wineasio-panel`): period_frames, periods, rt_priority, audio_cpu, callback_cpu,
  irq_cpus, cstate_max_latency, governor, rt_throttle, irq_thread_priority,
  usb_keep_awake, cpu_dma_latency, buffer_align, use_mmap, bt_rate, bt_idle_ms.
- Optional tuning is re-applied at every ASIO Start (apply-tuning) instead of
  installing boot units; failures are reported in tuning-status.json / notify-send.
- mmap write path (snd_pcm_mmap_begin/commit) and 64-byte aligned staging buffer are
  optional settings; both fall back to the classic path.
- 32-bit PE build (i386-windows/wineasio.dll + WoW64 x86_64-unix/wineasio.so) works
  with a thiscall ASIO host (IUnknown stdcall, ASIO methods thiscall); the registry
  device list must be written to both 64-bit and Wow6432Node views.

Full rationale and details: docs/UPSTREAM_RFC.md in the fork repository.
