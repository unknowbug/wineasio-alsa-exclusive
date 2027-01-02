#!/usr/bin/env bash
# Enumerate ALSA playback devices and write the WineASIO device configuration.
#
#   WINEPREFIX=/path/to/prefix scripts/enumerate-alsa-devices.sh [--all]
#
# Default: only USB-Audio cards. --all: every card with a playback PCM.
# The stable card:device -> slot mapping lives in
#   ${XDG_CONFIG_HOME:-$HOME/.config}/wineasio/slots.conf
# and survives card removal/replug.  The PE DLL reads the registry entries
# below HKLM\Software\WineASIO\Devices when registering or creating an object.
set -euo pipefail

ALL=0
if [ "${1:-}" = "--all" ]; then
    ALL=1
fi

: "${WINEPREFIX:?set WINEPREFIX to the Wine prefix}"
WINE_BIN=${WINE_BIN:-}
if [ -z "$WINE_BIN" ] && command -v wine >/dev/null 2>&1; then
    WINE_BIN=$(command -v wine)
fi
if [ -z "$WINE_BIN" ]; then
    for d in /opt/wine-stable /opt/wine-devel /opt/deepin-wine11-stable /usr; do
        if [ -x "$d/bin/wine" ]; then
            WINE_BIN=$d/bin/wine
            break
        fi
    done
fi
if [ -z "$WINE_BIN" ] || [ ! -x "$WINE_BIN" ]; then
    echo "wine binary not found" >&2
    exit 1
fi

CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/wineasio"
mkdir -p "$CONFIG_DIR"
SLOTMAP="$CONFIG_DIR/slots.conf"
MAX_SLOTS=${WINEASIO_MAX_SLOTS:-8}
HAVE_REG32=0
if [ -e "$WINEPREFIX/drive_c/windows/syswow64/reg.exe" ]; then
    HAVE_REG32=1
fi
reg32() {
    "$WINE_BIN" 'C:\windows\syswow64\reg.exe' "$@"
}
case "$MAX_SLOTS" in ''|*[!0-9]*) echo "WINEASIO_MAX_SLOTS must be a number" >&2; exit 2 ;; esac
[ "$MAX_SLOTS" -ge 1 ] && [ "$MAX_SLOTS" -le 64 ] || { echo "WINEASIO_MAX_SLOTS must be 1..64" >&2; exit 2; }
SINKMAP="$CONFIG_DIR/pipewire-sink-map.conf"
touch "$SLOTMAP"
export WINEPREFIX
export WINEDEBUG=-all

# Remove the old active device configuration, keeping slots.conf for stable
# card:device -> slot assignments.
"$WINE_BIN" reg delete 'HKLM\Software\WineASIO\Devices' /f >/dev/null 2>&1 || true
if [ "$HAVE_REG32" = 1 ]; then
    reg32 delete 'HKLM\Software\WineASIO\Devices' /f >/dev/null 2>&1 || true
fi

write_device_key() {
    slot=$1; disp=$2; desc=$3; devstr=$4
    "$WINE_BIN" reg add "HKLM\\Software\\WineASIO\\Devices\\${slot}" /v Name /d "$disp" /f >/dev/null
    "$WINE_BIN" reg add "HKLM\\Software\\WineASIO\\Devices\\${slot}" /v Description /d "$desc" /f >/dev/null
    "$WINE_BIN" reg add "HKLM\\Software\\WineASIO\\Devices\\${slot}" /v Device /d "$devstr" /f >/dev/null
    if [ "$HAVE_REG32" = 1 ]; then
        reg32 add "HKLM\\Software\\WineASIO\\Devices\\${slot}" /v Name /d "$disp" /f >/dev/null
        reg32 add "HKLM\\Software\\WineASIO\\Devices\\${slot}" /v Description /d "$desc" /f >/dev/null
        reg32 add "HKLM\\Software\\WineASIO\\Devices\\${slot}" /v Device /d "$devstr" /f >/dev/null
    fi
}

find_slot() {
    local key=$1 slot
    slot=$(awk -F= -v k="$key" '$1==k { print $2 }' "$SLOTMAP" | tail -1)
    if [ -n "$slot" ]; then
        printf '%s\n' "$slot"
        return 0
    fi
    for slot in $(seq 1 "$MAX_SLOTS"); do
        if ! grep -qE "^[^=]+=${slot}$" "$SLOTMAP"; then
            printf '%s=%s\n' "$key" "$slot" >> "$SLOTMAP"
            printf '%s\n' "$slot"
            return 0
        fi
    done
    return 1
}

found=0
while IFS='|' read -r card id name; do
    [ -n "$card" ] || continue
    cardfmt=$(printf '%02d' "$card")
    count=0

    while IFS= read -r dev; do
        [ -n "$dev" ] || continue
        devnum=$((10#$dev))
        key="${id}:${devnum}"
        slot=$(find_slot "$key") || {
            echo "WineASIO: slot table full, skipping $key" >&2
            continue
        }
        if [ "$count" -gt 0 ]; then
            disp="$name (dev $devnum)"
        else
            disp="$name"
        fi
        desc="WineASIO Driver ($disp)"
        devstr="hw:CARD=${id},DEV=${devnum}"

        write_device_key "$slot" "$disp" "$desc" "$devstr"
        echo "WineASIO slot $slot: $devstr ($disp)"
        found=$((found + 1))
        count=$((count + 1))
    done < <(awk -F'[-: ]+' -v c="$cardfmt" '$1==c && /playback/ { print $2 }' /proc/asound/pcm)
done < <(awk -v all="$ALL" '
    /\[/ && /:/ {
        if (all == 0 && $0 !~ /USB-Audio/) next
        card = $1
        line = $0
        id = line
        if (match(line, /\[[^]]+\]/))
            id = substr(line, RSTART + 1, RLENGTH - 2)
        gsub(/ /, "", id)
        name = line
        sub(/^.* - /, "", name)
        sub(/[[:space:]]+$/, "", name)
        printf "%d|%s|%s\n", card, id, name
    }' /proc/asound/cards)

# Bluetooth A2DP source devices exposed through the BlueALSA backend.  The
# registry entry carries the MAC; the helper resolves the actual PCM and its
# transport rate when the ASIO device is opened.
if command -v bluetoothctl >/dev/null 2>&1 && command -v bluealsa-cli >/dev/null 2>&1; then
    while IFS='|' read -r mac bname; do
        [ -n "$mac" ] || continue
        info=$(timeout 5 bluetoothctl info "$mac" 2>/dev/null || true)
        if ! printf '%s\n' "$info" | grep -q 'Paired: yes'; then
            continue
        fi
        if ! printf '%s\n' "$info" | grep -qE '0000110b|0000110d'; then
            continue
        fi
        key="bluealsa:${mac}"
        slot=$(find_slot "$key") || {
            echo "WineASIO: slot table full, skipping $key" >&2
            continue
        }
        disp="Bluetooth: ${bname:-$mac}"
        desc="WineASIO Driver (${disp})"
        devstr="bluealsa:DEV=${mac},PROFILE=a2dp"
        write_device_key "$slot" "$disp" "$desc" "$devstr"
        echo "WineASIO slot $slot: $devstr ($disp)"
        found=$((found + 1))
    done < <(bluetoothctl devices 2>/dev/null | awk '/^Device /{print $2 "|" substr($0, index($0,$3))}')
fi

# Build the runtime sink-name -> ALSA device map used without invoking pactl.
: > "$SINKMAP"
if command -v pactl >/dev/null 2>&1; then
    while IFS='|' read -r sink cardnum; do
        [ -n "$sink" ] || continue
        if [ -r "/proc/asound/card${cardnum}/id" ]; then
            cardid=$(cat "/proc/asound/card${cardnum}/id")
            printf '%s|hw:CARD=%s,DEV=0\n' "$sink" "$cardid" >> "$SINKMAP"
        fi
    done < <(LC_ALL=C pactl list sinks 2>/dev/null | awk '
        function flush() {
            if (name != "" && card != "")
                print name "|" card
            name = ""; card = ""
        }
        /^Sink #/ { flush() }
        /^[[:space:]]*Name: / {
            name = $0
            sub(/^[[:space:]]*Name: /, "", name)
        }
        /alsa\.card = "/ {
            card = $0
            sub(/^.*alsa\.card = "/, "", card)
            sub(/".*/, "", card)
        }
        END { flush() }')
fi

echo "WineASIO: configured $found playback device(s); sink map: $SINKMAP"
