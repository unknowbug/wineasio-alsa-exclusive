#!/usr/bin/env bash
# Configure (or restore) the WirePlumber split profile used by the
# WineASIO BlueALSA route.
#
#   scripts/wineasio-bluetooth-setup.sh enable
#   scripts/wineasio-bluetooth-setup.sh disable
#   scripts/wineasio-bluetooth-setup.sh status
#
# `enable` keeps the normal PipeWire Bluetooth path active while putting
# WirePlumber into split mode.  The lease helper stops
# wireplumber@bluetooth only while WineASIO owns the A2DP transport.
# `disable` returns to the original single-instance wireplumber.service.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
ACTION=${1:-status}
POLICY=/etc/dbus-1/system.d/99-wineasio-bluealsa.conf
RATE_DROPIN=/etc/systemd/system/bluealsa.service.d/10-wineasio.conf
SETTINGS="${XDG_CONFIG_HOME:-$HOME/.config}/wineasio/settings.conf"

if [ "$(id -u)" -eq 0 ]; then
    echo "Run this script as the desktop user; it uses systemctl --user." >&2
    exit 2
fi

need_sudo() {
    sudo -n true 2>/dev/null || {
        echo "This step needs passwordless sudo for the system BlueALSA service." >&2
        exit 3
    }
}

write_policy() {
    local user=$1
    need_sudo
    if [ -f "$POLICY" ] && grep -q "policy user=\"$user\"" "$POLICY"; then
        return 0
    fi
    sudo -n tee "$POLICY" >/dev/null <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="$user">
    <allow send_destination="org.bluealsa"/>
  </policy>
</busconfig>
EOF
    sudo -n systemctl reload dbus 2>/dev/null || sudo -n systemctl restart dbus
}

write_rate_dropin() {
    local rate=${WINEASIO_BT_RATE:-}
    if [ -z "$rate" ] && [ -f "$SETTINGS" ]; then
        rate=$(awk -F= '$1=="bt_rate" {print $2}' "$SETTINGS" | tail -1)
    fi
    rate=${rate:-44100}
    need_sudo
    if [ "$rate" = "44100" ]; then
        sudo -n mkdir -p "$(dirname "$RATE_DROPIN")"
        sudo -n tee "$RATE_DROPIN" >/dev/null <<'EOF'
[Service]
ExecStart=
ExecStart=/usr/bin/bluealsa -S -p a2dp-source -p a2dp-sink --a2dp-force-audio-cd
EOF
    else
        sudo -n rm -f "$RATE_DROPIN"
        sudo -n rmdir "$(dirname "$RATE_DROPIN")" 2>/dev/null || true
    fi
    sudo -n systemctl daemon-reload
}

remove_rate_dropin() {
    need_sudo
    sudo -n rm -f "$RATE_DROPIN"
    sudo -n rmdir "$(dirname "$RATE_DROPIN")" 2>/dev/null || true
    sudo -n systemctl daemon-reload
}

enable() {
    write_policy "$(id -un)"
    write_rate_dropin
    # The BlueALSA package enables its daemon by default.  In route A the
    # helper starts it only while a BlueALSA lease is held; leaving it enabled
    # at boot would race WirePlumber for the A2DP profile.
    need_sudo
    sudo -n systemctl disable --now bluealsa-aplay.service >/dev/null 2>&1 || true
    sudo -n systemctl disable --now bluealsa.service >/dev/null 2>&1 || true

    # wireplumber.service is enabled in the vendor/global user scope; a plain
    # user disable does not stop it from starting at the next login.  Mask it
    # in the user scope so only the split instances start.
    systemctl --user mask --now wireplumber.service >/dev/null 2>&1 || true
    systemctl --user enable wireplumber@policy.service wireplumber@audio.service \
        wireplumber@video-capture.service wireplumber@bluetooth.service >/dev/null
    systemctl --user start wireplumber@policy.service wireplumber@audio.service \
        wireplumber@video-capture.service wireplumber@bluetooth.service
    # A provider switch can leave the card on the HFP profile.  A fresh
    # monitor re-registers A2DP and restores the high-quality sink.
    systemctl --user restart wireplumber@bluetooth.service

    echo "WirePlumber split mode enabled; normal Bluetooth is handled by WirePlumber."
    echo "BlueALSA is installed but stopped; wineasio-btctl starts it on demand."
}

disable() {
    systemctl --user disable --now wireplumber@policy.service wireplumber@audio.service \
        wireplumber@video-capture.service wireplumber@bluetooth.service >/dev/null 2>&1 || true
    systemctl --user unmask wireplumber.service >/dev/null 2>&1 || true
    systemctl --user enable --now wireplumber.service
    need_sudo
    sudo -n systemctl disable --now bluealsa.service >/dev/null 2>&1 || true
    if [ -f "$POLICY" ]; then
        sudo -n rm -f "$POLICY"
        sudo -n systemctl reload dbus 2>/dev/null || sudo -n systemctl restart dbus
    fi
    remove_rate_dropin
    echo "Restored single-instance wireplumber.service."
}

status() {
    echo "wireplumber.service: $(systemctl --user is-enabled wireplumber.service 2>/dev/null || true) / $(systemctl --user is-active wireplumber.service 2>/dev/null || true)"
    for unit in policy audio video-capture bluetooth; do
        printf 'wireplumber@%s: %s / %s\n' "$unit" \
            "$(systemctl --user is-enabled "wireplumber@${unit}.service" 2>/dev/null || true)" \
            "$(systemctl --user is-active "wireplumber@${unit}.service" 2>/dev/null || true)"
    done
    echo "bluealsa.service: $(systemctl is-enabled bluealsa 2>/dev/null || true) / $(systemctl is-active bluealsa 2>/dev/null || true)"
    echo "bluealsa-aplay.service: $(systemctl is-enabled bluealsa-aplay 2>/dev/null || true) / $(systemctl is-active bluealsa-aplay 2>/dev/null || true)"
    echo "DBus policy: $([ -f "$POLICY" ] && echo present || echo absent)"
    echo "BlueALSA rate drop-in: $([ -f "$RATE_DROPIN" ] && echo present || echo absent)"
}

case "$ACTION" in
    enable) enable ;;
    disable) disable ;;
    status) status ;;
    *) echo "usage: $0 {enable|disable|status}" >&2; exit 2 ;;
esac
