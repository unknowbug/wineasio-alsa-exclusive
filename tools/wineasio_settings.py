"""Shared WineASIO runtime settings (read by the Unix backend)."""

import os


DEFAULTS = {
    "period_frames": 256,
    "periods": 4,
    "rt_priority": 80,
    "bt_rate": 44100,
    "bt_idle_ms": 2000,
}

ORDER = ("period_frames", "periods", "rt_priority", "bt_rate", "bt_idle_ms")


def config_dir():
    return os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"),
                        "wineasio")


def settings_path():
    return os.path.join(config_dir(), "settings.conf")


def load_settings():
    data = dict(DEFAULTS)
    try:
        with open(settings_path(), "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                key, value = line.split("=", 1)
                key = key.strip()
                if key in data:
                    try:
                        data[key] = int(value.strip())
                    except ValueError:
                        pass
    except OSError:
        pass
    return data


def validate(key, value):
    try:
        value = int(value)
    except (TypeError, ValueError):
        raise ValueError(f"{key} must be an integer")
    if key == "period_frames" and not 16 <= value <= 8192:
        raise ValueError("period_frames must be 16..8192")
    if key == "periods" and not 1 <= value <= 16:
        raise ValueError("periods must be 1..16")
    if key == "rt_priority" and not 0 <= value <= 99:
        raise ValueError("rt_priority must be 0..99")
    if key == "bt_rate" and value not in (44100, 48000):
        raise ValueError("bt_rate must be 44100 or 48000")
    if key == "bt_idle_ms" and not 0 <= value <= 60000:
        raise ValueError("bt_idle_ms must be 0..60000")
    if key not in DEFAULTS:
        raise ValueError(f"unknown setting: {key}")
    return value


def save_settings(changes):
    data = load_settings()
    for key, value in changes.items():
        data[key] = validate(key, value)
    os.makedirs(config_dir(), exist_ok=True)
    path = settings_path()
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("# WineASIO runtime settings. Applied on the next ASIO stream/Init.\n")
        for key in ORDER:
            f.write(f"{key}={data[key]}\n")
    os.replace(tmp, path)
    return data
