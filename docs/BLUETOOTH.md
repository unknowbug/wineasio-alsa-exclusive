# Bluetooth (BlueALSA) backend — route A

Status: experimental, working on the development machine with a Shure BT2.
This is the Linux analogue of Windows WASAPI Exclusive on a Bluetooth
endpoint, not a bit-perfect or USB-level direct path.
Upstream BlueALSA project: [arkq/bluez-alsa](https://github.com/arkq/bluez-alsa).

## Goal

- An explicit Bluetooth ASIO device opens an ALSA PCM provided by BlueALSA:
  `bluealsa:DEV=XX:XX:XX:XX:XX:XX,PROFILE=a2dp`.
- WineASIO opens that PCM directly instead of going through the PipeWire
  Bluetooth graph.  BlueALSA's default single-client PCM gives `EBUSY` to a
  second client, so this has the "exclusive endpoint" behaviour of WASAPI
  Exclusive.
- The endpoint has one fixed rate, selected by `WINEASIO_BT_RATE` (default
  `48000`).  WineASIO does not resample.  Enable Foobar's DSP resampler (or
  another player-side resampler) if the source rate differs; `CanSampleRate`
  accepts only the fixed endpoint rate and returns `ASE_NoClock` otherwise.
- A2DP encoding, BlueZ and the Bluetooth link remain in the path.  The result
  is lossy and is not a replacement for wired ALSA `hw:` output.
- On Stop, WineASIO closes the PCM but keeps the BlueALSA/A2DP ownership for a
  configurable grace period.  A Start inside that window resumes without an
  A2DP reconnect.  If the grace expires, or the ASIO host exits, BlueALSA is
  stopped and WirePlumber/PipeWire takes the Bluetooth device back.

## WirePlumber split mode

BlueZ allows one owner of an A2DP profile.  PipeWire/WirePlumber and BlueALSA
cannot own the same A2DP profile at the same time.  The setup script switches
WirePlumber to split instances:

- `wireplumber.service` (main) is masked in the user scope.
- `wireplumber@policy`, `wireplumber@audio`, `wireplumber@video-capture` stay
  active.
- `wireplumber@bluetooth` is the normal Bluetooth owner.  The WineASIO helper
  stops it while BlueALSA owns the device.

The script is reversible:

```sh
scripts/wineasio-bluetooth-setup.sh enable
scripts/wineasio-bluetooth-setup.sh status
scripts/wineasio-bluetooth-setup.sh disable
```

`disable` restores the original single-instance `wireplumber.service`.

## Install

On Debian/Deepin:

```sh
sudo apt install bluez-alsa-utils
WINEASIO_BLUETOOTH=1 WINEPREFIX=/path/to/prefix scripts/register-wineasio.sh
```

`register-wineasio.sh` copies `wineasio-btctl` and
`wineasio-bluetooth-setup.sh` to
`${XDG_CONFIG_HOME:-$HOME/.config}/wineasio/bin/`, enumerates both wired ALSA
devices and paired A2DP-capable Bluetooth devices, and (with
`WINEASIO_BLUETOOTH=1`) enables the split profile.  The D-Bus policy file is
written for the desktop user because the Debian BlueALSA policy only grants
root and the `audio` group.

The current prototype helper uses `sudo -n systemctl` for the system
`bluealsa.service`.  A production install can replace this with a small
system service or a narrow polkit rule; the WineASIO side only executes
`wineasio-btctl`.

## Runtime

The standard `WineASIO` entry follows the default sink.  A `bluez_output.*`
default sink is mapped to its BlueALSA PCM; other sinks map to `hw:` as
before.  Bluetooth devices also get explicit slot entries in the registry:

```text
HKLM\Software\WineASIO\Devices\<slot>
    Device  bluealsa:DEV=<MAC>,PROFILE=a2dp
```

The helper state is written to
`~/.config/wineasio/bluealsa-state.{json,env}` for diagnostics and for the
helper's own grace/release handling.  The WineASIO endpoint uses the fixed
`WINEASIO_BT_RATE` (default `44100`), not the helper's observed transport
rate.  BlueALSA is asked to configure the PCM at that fixed rate when the
ASIO stream starts.  For the default 44.1 kHz policy the setup script writes
a `bluealsa.service` drop-in with `--a2dp-force-audio-cd`; otherwise some
devices default the A2DP transport to 48 kHz and the fixed 44.1 configuration
fails.  Re-run `wineasio-bluetooth-setup.sh enable` after changing the fixed
rate so the drop-in matches.  Different Foobar track rates therefore require
the player's resampler; the driver does no hidden resampling.

Useful environment variables:

```text
WINEASIO_BT_IDLE_MS    Stop grace in milliseconds (default 2000)
WINEASIO_BT_RATE       Fixed endpoint rate (default 44100; e.g. 48000)
WINEASIO_BTCTL         Override the helper path (development/testing)
```

Manual control:

```sh
~/.config/wineasio/bin/wineasio-btctl status
~/.config/wineasio/bin/wineasio-btctl acquire 00:0E:DD:0B:4E:A1
~/.config/wineasio/bin/wineasio-btctl release
```

## Measured on the development machine (Shure BT2)

- BlueALSA PCM: `S16_LE`, SBC; the endpoint is fixed to `48000` by default.
- Second client opening the same PCM: `EBUSY`.
- `SetSampleRate(44100)` on the fixed-44100 endpoint returns `ASE_NoClock`
  (-995); Foobar's resampler must be enabled for 44.1 kHz sources.
- Acquire (WirePlumber -> BlueALSA): about 1.2 s, including the A2DP
  transport setup.
- Stop -> Start inside the grace: about 60–90 ms, no A2DP reconnect.
- Release (BlueALSA -> WirePlumber/PipeWire): typically 3–4 s when WirePlumber
  re-registers A2DP.  The helper requests the remote A2DP profile through
  BlueZ `Device1.ConnectProfile` and waits for WirePlumber's A2DP sink; it does
  not drop and reconnect an already connected headset.  A reconnect remains a
  last-resort fallback when a device refuses the profile switch.
- Release is serialized with a lock and clears the stop token before switching
  services.  `asio_stop()`'s delayed release and `asio_exit()`'s immediate
  release therefore cannot both run the stop/restart cycle concurrently; that
  race previously produced duplicate connection notifications.

## Limits

- The A2DP transport is lossy; this cannot be bit-perfect.
- BlueALSA's single-client rule is a daemon resource limit, not a formal
  ALSA exclusive-mode API; it is operationally equivalent for our purpose.
- The endpoint is fixed to `WINEASIO_BT_RATE`; the driver does no resampling.
  The user/player must resample before ASIO.  Changing the A2DP transport rate
  at runtime remains device/BlueZ dependent and is not part of the seamless
  path.
- Stop grace trades a faster return to PipeWire against no reconnect on track
  changes.  Tune `WINEASIO_BT_IDLE_MS`.
- If another application needs Bluetooth while the grace is active, it waits
  until the grace expires and the helper completes the hand-back.

## Rollback

```sh
scripts/wineasio-bluetooth-setup.sh disable
sudo systemctl disable --now bluealsa.service
```

The wired ALSA `hw:` path is unchanged; no Bluetooth setup is required for
USB/PCIe/HDA/HDMI audio.
