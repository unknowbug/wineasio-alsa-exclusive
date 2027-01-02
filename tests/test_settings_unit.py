#!/usr/bin/env python3
"""Hardware-independent unit tests for wineasio_settings validation."""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from wineasio_settings import DEFAULTS, normalize_cpu_list, validate  # noqa: E402


def check(*cases):
    for key, value, expected in cases:
        got = validate(key, value)
        assert got == expected, (key, value, got, expected)


check(("period_frames", "512", 512), ("periods", "4", 4), ("rt_priority", "80", 80),
      ("audio_cpu", "-1", -1), ("callback_cpu", "-1", -1), ("irq_cpus", "0-2", "0,1,2"),
      ("cstate_max_latency", "20", 20), ("governor", "powersave", "powersave"),
      ("rt_throttle", "950000", 950000), ("irq_thread_priority", "90", 90),
      ("usb_keep_awake", "0", 0), ("cpu_dma_latency", "10", 10),
      ("buffer_align", "64", 64), ("use_mmap", "1", 1), ("bt_rate", "48000", 48000),
      ("bt_idle_ms", "2000", 2000))
for key, value in (("period_frames", 1), ("rt_priority", 100), ("cstate_max_latency", 2000000),
                   ("rt_throttle", 10), ("irq_thread_priority", 120), ("buffer_align", 32),
                   ("use_mmap", 2), ("usb_keep_awake", 2), ("bt_rate", 32000)):
    try:
        validate(key, value)
    except ValueError:
        pass
    else:
        raise AssertionError(f"{key}={value} should be rejected")
assert set(DEFAULTS) >= {"period_frames", "periods", "rt_priority", "audio_cpu", "callback_cpu",
                         "irq_cpus", "cstate_max_latency", "governor", "rt_throttle",
                         "irq_thread_priority", "usb_keep_awake", "cpu_dma_latency",
                         "buffer_align", "use_mmap", "bt_rate", "bt_idle_ms"}
print("settings unit tests: OK")
