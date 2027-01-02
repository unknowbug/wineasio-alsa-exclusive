# RFC: optional direct ALSA backend for WineASIO (Wine 11 PE/unixlib)

Status: draft for discussion with the WineASIO maintainers
Reference implementation: `wineasio-alsa-exclusive`

## Summary

Add an optional Unix backend that maps ASIO directly to ALSA `hw:` PCM devices instead of going through JACK. Keep the existing JACK backend as the default for existing WineASIO users. The direct backend provides:

- ASIO device names that correspond to real ALSA cards;
- hardware-exclusive access while an ASIO stream is active;
- `SetSampleRate()` through ALSA `hw_params`;
- an optional `pw-reserve` call so PipeWire/WirePlumber releases the card while ASIO owns it;
- the existing PE-side ASIO COM object and unixlib callback bridge unchanged.

The proposed change is a backend option, not a removal of the JACK path.

## Context

The Wine 11 PE/unixlib port maintained in `giang17/wineasio` v1.6.3 provides the Windows-side ASIO COM object and a Unix unixlib. In the current tree the Unix side is a JACK client.

A JACK-based WineASIO can be exclusive when a standalone `jackd` owns an ALSA `hw:` device, but JACK2 fixes the server sample rate at startup. Dynamic sample-rate changes during a stream require a server restart and client reconnect. PipeWire's JACK library exposes `jack_set_sample_rate`, but PipeWire is a mixing server, so the hardware-exclusive path is lost. This leaves a gap for users who want both hardware exclusivity and per-track sample-rate changes (for example, a media player selecting 44.1 kHz and 192 kHz files).

A direct ALSA backend fills that gap without adding another server. The reference implementation is a standalone extraction; upstream integration would need a build-time backend selector and a generalized device table.

## Reference implementation

- `asio_alsa.c`: Unix unixlib backend.
- `asio_pe.c`: Wine 11 PE side, with the standard default entry and eight fixed slot entries loaded from registry configuration.
- `unixlib.h`: existing PE/unixlib parameter ABI.
- `pw-reserve`: optional external helper. The child is started with `fork`/`exec` before `snd_pcm_open`; it is terminated when the ASIO stream exits. `pw-reserve` is a D-Bus `org.freedesktop.ReserveDevice1` client and is not part of the sample path.
- `scripts/enumerate-alsa-devices.sh`: enumerates `/proc/asound`, maintains a stable card:device slot map, writes `HKLM\Software\WineASIO\Devices\<slot>` (both 64-bit and 32-bit Wow6432Node views), and generates the PipeWire sink-to-ALSA map.
- Default sink resolution asks PipeWire metadata first (`pw-metadata -n default`, `default.audio.sink` / `default.configured.audio.sink`), then `pactl`, then the WirePlumber `default-nodes` state file.
- Runtime settings (`settings.conf`, `wineasio-ctl`, GTK `wineasio-panel`): period_frames, periods, rt_priority, audio_cpu, callback_cpu, irq_cpus, cstate_max_latency, governor, rt_throttle, irq_thread_priority, usb_keep_awake, cpu_dma_latency, buffer_align, use_mmap, bt_rate, bt_idle_ms.  All are optional; the default path is identical to a plain direct-ALSA implementation.
- Optional tuning is re-applied at ASIO Start (`wineasio-ctl apply-tuning`, spawned detached before PCM setup, `sudo -n` only), not by boot units; failures are written to `tuning-status.json` and notified via `notify-send`.

Audio path:

```text
ASIO host -> PE DLL (ASIO COM) -> unixlib -> snd_pcm_writei(hw:) -> ALSA hardware
```
An optional mmap write path (`use_mmap=1`) writes directly into the ALSA ring
via `snd_pcm_mmap_begin/commit`; the default remains `snd_pcm_writei` (RW
interleaved).  An optional 64-byte aligned staging buffer (`buffer_align=64`)
is also available.

The existing eventfd callback hand-off is reused:

1. The Unix audio thread advances the sample clock and posts a cycle to the PE callback thread.
2. The PE callback thread calls the host `bufferSwitch`, then acknowledges.
3. The Unix thread consumes the ASIO Int32LSB buffers and converts them to the highest device-supported format (`S32_LE`, `S24_3LE`, `S24_LE`, `S16_LE`), then writes one ALSA period.

There is no resampling inside WineASIO. The exact rate is requested with `snd_pcm_hw_params_set_rate()` and verified with `snd_pcm_hw_params_get_rate()`. The audio thread requests `SCHED_FIFO` priority 80 and blocks on ALSA/futex; a permission failure leaves the inherited nice level in place. The audio buffer is mlcked and prefaulted, and `sw_params` uses `avail_min=period` and `start_threshold=buffer-period`.

## Sample-rate behavior

- The card's usable rates are queried from ALSA's constraint set (`snd_pcm_hw_params_test_rate`/constraint query) without committing `hw_params`; this avoids clock switching during rate probing on USB devices.
- `CanSampleRate()` answers from that list.
- `SetSampleRate()` reconfigures the PCM with `snd_pcm_hw_free()` followed by new `hw_params`, only while the stream is in Prepared/Initialized state.
- A rate the hardware rejects returns `ASE_NoClock`.
- The reference implementation uses period size 256 frames and 4 periods, giving a 1024-frame buffer. It reports period size 256 to the host.

## Exclusive behavior

- `snd_pcm_open()` uses the ALSA `hw:` device, which is exclusive at the ALSA level.
- If the card is managed by WirePlumber, the backend starts `pw-reserve -n Audio<card> -a WineASIO -p 100 -r` and retries `snd_pcm_open` for up to 2 seconds while the reservation is acquired.
- While held, PipeWire removes the card's sink/source nodes; the card disappears from desktop audio-device selectors.
- On stream exit the helper is terminated and WirePlumber reacquires the card. The device reappears. The system default sink may remain on a fallback device.

## Reference validation results

| Device | Format | Rate | Result |
|---|---:|---:|---|
| XMOS USB Audio 2.0 (`hw:CARD=X20,DEV=0`) | S32_LE | 44100 | Accepted, `hw_params` and stream state verified |
| XMOS USB Audio 2.0 | S32_LE | 192000 | Accepted, `hw_params` and stream state verified |
| PCM2902 / Behringer (`hw:CARD=CODEC,DEV=0`) | S16_LE | 48000 | Accepted |
| PCM2902 / Behringer | S16_LE | 192000 | `ASE_NoClock` |

Additional observations:

- `Stop -> SetSampleRate -> Start` across 44100, 192000, 44100, 48000 completed with a measured 0 ms Start call in the test host.
- `org.freedesktop.ReserveDevice1.Audio3` and `Audio5` were owned by `pw-reserve` during playback and returned to WirePlumber after exit.
- No `pw-reserve` child processes remained after the test host exited.

## Limitations of the reference implementation

- Stereo playback only: 2 outputs and 0 inputs.
- Preferred period is 256 frames / 4 periods by default (configurable via `period_frames` / `periods`); the backend falls back to device-supported values and reports actual sizes.
- Newly plugged/unplugged cards require re-running the enumeration/registration script and restarting the host to refresh the ASIO device list (an optional `scripts/wineasio-hotplug-watch` helper re-enumerates and notifies). The active ASIO device reopens on the next Start after a loss and exposes `GetErrorMessage` text.
- Default ASIO entry maps the current PipeWire default sink (via `pw-metadata`, `pactl` or the WirePlumber state file) to its ALSA card; non-ALSA defaults fall back to the shared ALSA `default` PCM.
- Linux x86_64 (and 32-bit WoW64 PE) Wine 11 PE/unixlib were the tested targets. The 32-bit PE DLL uses thiscall for ASIO methods (IUnknown remains stdcall).
- Capture, multichannel and DSD/DoP are unimplemented.

## Proposed upstream integration

1. Add a build-time backend selector. The reference repository is already ALSA-only; upstream should preserve JACK as the default backend.
2. The reference uses `/proc/asound` enumeration plus registry-configured slots and a stable slot map; upstream may integrate this or replace it with a settings UI.
3. Make `pw-reserve` optional and document the PipeWire device-reservation behavior.
4. Reuse the PE/unixlib callback bridge and ASIO COM implementation.
5. Keep the existing JACK backend and its sample-rate behavior for JACK2 users.
6. Document the exclusive semantics and the fact that a reserved card disappears from PipeWire's device list.

## Open questions

- Is an optional direct ALSA backend acceptable alongside the JACK backend?
- Should backend selection be build-time, runtime, or a separate unixlib target?
- Should device discovery live in WineASIO, a settings file, or the registry?
- Is `pw-reserve` acceptable as an optional runtime helper, with direct `snd_pcm_open` as the fallback when it is absent?
- Which parts should be generalized before an upstream PR (capture, buffer sizing, multichannel, device enumeration)?

## License

WineASIO library code is LGPL-2.1. The reference implementation keeps the upstream license files and attribution.
