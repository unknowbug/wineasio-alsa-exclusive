"""Shared WineASIO runtime settings (read by the Unix backend)."""

import os


DEFAULTS = {
    "period_frames": 256,
    "periods": 4,
    "rt_priority": 80,
    "audio_cpu": -1,
    "callback_cpu": -1,
    "irq_cpus": "",
    "cstate_max_latency": -1,
    "governor": "",
    "rt_throttle": -1,
    "irq_thread_priority": -1,
    "usb_keep_awake": 0,
    "cpu_dma_latency": -1,
    "buffer_align": 0,
    "use_mmap": 0,
    "bt_rate": 44100,
    "bt_idle_ms": 2000,
}

ORDER = ("period_frames", "periods", "rt_priority", "audio_cpu", "callback_cpu", "irq_cpus",
         "cstate_max_latency", "governor", "rt_throttle", "irq_thread_priority",
         "usb_keep_awake", "cpu_dma_latency", "buffer_align", "use_mmap",
         "bt_rate", "bt_idle_ms")


def _invoking_home():
    """Home of the desktop user when the tool runs as root via pkexec/sudo."""
    if os.geteuid() == 0:
        uid = os.environ.get("PKEXEC_UID") or os.environ.get("SUDO_UID")
        if uid and uid.isdigit():
            try:
                import pwd
                return pwd.getpwuid(int(uid)).pw_dir
            except (KeyError, ValueError):
                pass
    return os.path.expanduser("~")


def config_dir():
    xdg = os.environ.get("XDG_CONFIG_HOME")
    if xdg and os.geteuid() != 0:
        return os.path.join(xdg, "wineasio")
    return os.path.join(_invoking_home(), ".config", "wineasio")


def settings_path():
    return os.path.join(config_dir(), "settings.conf")


def normalize_cpu_list(value):
    """Normalize a CPU list such as '0,4' or '1-3' against the local CPU count."""
    text = str(value).strip()
    if not text:
        return ""
    ncpu = os.cpu_count() or 1
    cpus = set()
    for part in text.split(","):
        part = part.strip()
        if not part:
            raise ValueError("irq_cpus contains an empty element")
        if "-" in part:
            a, _, b = part.partition("-")
            if not a.isdigit() or not b.isdigit():
                raise ValueError("irq_cpus must look like 0,4 or 2-5")
            lo, hi = int(a), int(b)
            if lo > hi:
                raise ValueError("irq_cpus range is reversed")
            if hi >= ncpu:
                raise ValueError(f"irq_cpus CPUs must be 0..{ncpu - 1}")
            cpus.update(range(lo, hi + 1))
        else:
            if not part.isdigit():
                raise ValueError("irq_cpus must look like 0,4 or 2-5")
            n = int(part)
            if n >= ncpu:
                raise ValueError(f"irq_cpus CPUs must be 0..{ncpu - 1}")
            cpus.add(n)
    return ",".join(str(c) for c in sorted(cpus))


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
                if key not in data:
                    continue
                value = value.strip()
                if key in ("irq_cpus", "governor"):
                    data[key] = value
                    continue
                try:
                    data[key] = int(value)
                except ValueError:
                    pass
    except OSError:
        pass
    return data


def validate(key, value):
    if key not in DEFAULTS:
        raise ValueError(f"unknown setting: {key}")
    if key == "irq_cpus":
        return normalize_cpu_list(value)
    if key == "governor":
        text = str(value).strip()
        if text and (len(text) > 32 or not all(c.isalnum() or c in "_-" for c in text)):
            raise ValueError("governor must be a governor name or empty")
        return text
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
    if key == "audio_cpu":
        ncpu = os.cpu_count() or 1
        if value != -1 and not 0 <= value < ncpu:
            raise ValueError(f"audio_cpu must be -1 or 0..{ncpu - 1}")
    if key == "callback_cpu":
        ncpu = os.cpu_count() or 1
        if value != -1 and not 0 <= value < ncpu:
            raise ValueError(f"callback_cpu must be -1 or 0..{ncpu - 1}")
    if key == "cstate_max_latency":
        if value != -1 and not 0 <= value <= 1000000:
            raise ValueError("cstate_max_latency must be -1 (no limit) or 0..1000000")
    if key == "rt_throttle":
        if value != -1 and not 1000 <= value <= 1000000:
            raise ValueError("rt_throttle must be -1 (unmanaged) or 1000..1000000")
    if key == "irq_thread_priority":
        if value != -1 and not 1 <= value <= 99:
            raise ValueError("irq_thread_priority must be -1 (unmanaged) or 1..99")
    if key == "buffer_align" and value not in (0, 64):
        raise ValueError("buffer_align must be 0 or 64")
    if key == "use_mmap" and value not in (0, 1):
        raise ValueError("use_mmap must be 0 or 1")
    if key == "usb_keep_awake" and value not in (0, 1):
        raise ValueError("usb_keep_awake must be 0 or 1")
    if key == "cpu_dma_latency":
        if value != -1 and not 0 <= value <= 1000000:
            raise ValueError("cpu_dma_latency must be -1 (unmanaged) or 0..1000000")
    if key == "bt_rate" and value not in (44100, 48000):
        raise ValueError("bt_rate must be 44100 or 48000")
    if key == "bt_idle_ms" and not 0 <= value <= 60000:
        raise ValueError("bt_idle_ms must be 0..60000")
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
