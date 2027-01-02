# Linux system tuning for the direct ALSA backend

The driver already opens an ALSA `hw:` device directly. The remaining tuning is
about scheduling and USB transport, not sample processing. Keep the quality
policy: no resampling, mixing, volume processing, or dither is added by these
settings.

## Realtime permission and limits

The ALSA audio thread requests `SCHED_FIFO` priority 80. On success it preempts
normal desktop work while it runs, then blocks in ALSA/futex. On failure it
keeps the inherited nice level.

Check the session limit:

```sh
ulimit -r        # must be >= 80
```

For a dedicated audio user, a limits drop-in can provide the permission:

```text
# /etc/security/limits.d/90-wineasio-rt.conf
your_user  -  rtprio  95
your_user  -  memlock unlimited
```

Log out and back in for a login-session limit change to take effect.

## RT throttling

Keep the kernel RT bandwidth guard:

```sh
cat /proc/sys/kernel/sched_rt_runtime_us
# 950000: 5% of each period remains for normal tasks
```

Avoid `1000000` (`-1` or the full period): it disables the guard and makes a
stuck RT thread able to lock the desktop.

A persistent setting:

```text
# /etc/sysctl.d/99-wineasio-rt.conf
kernel.sched_rt_runtime_us = 950000
```

## CPU and USB

These settings affect latency and jitter, never the sample stream:

```sh
# CPU governor is a per-machine listening test, not a fixed rule.
# The reference machine preferred powersave after the realtime changes;
# compare powersave/performance at matched level on your own CPU and board.
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    cat "$f"
done

# keep the audio device powered (device-specific path)
echo on | sudo tee /sys/bus/usb/devices/1-1.1/power/control >/dev/null

# XMOS/CODEC on this machine share the xHCI controller at 06:00.3 (IRQ 48)
grep xhci /proc/interrupts
cat /proc/irq/48/smp_affinity_list
```

`threadirqs` is a kernel boot parameter and is not toggled by WineASIO; add it
to the bootloader command line yourself if you want to try it. When active,
the xHCI IRQ becomes a kernel thread (`irq/<N>-xhci_hcd`). The root-only page
of the control panel, `wineasio-admin irq-threads` and
`wineasio-admin set-irq-thread-priority PRIO` (or
`wineasio-ctl set-irq-thread-priority PRIO`) list those threads and set their
`SCHED_FIFO` priority with `chrt`. Keep the IRQ thread priority above the
`SCHED_FIFO 80` audio thread; otherwise the audio thread can starve the USB
interrupt thread. With hard IRQs the interrupt handler preempts user RT work.

## USB audio IRQ affinity and audio-thread CPU

The driver can pin its ALSA audio thread to one CPU with the `audio_cpu`
setting (`-1` = no affinity). `wineasio-admin` can pin the xHCI IRQ that
serves the USB audio device(s) to a CPU list. Keeping both on different
physical cores means USB interrupt/softirq work never lands on the CPU
running the RT audio thread.

Discover the IRQs serving USB audio-class devices (vendor:product printed per
device):

```sh
wineasio-admin usb-audio-irqs
# 48  0000:06:00.3  0-23  20b1:0002
# 48  0000:06:00.3  0-23  08bb:2902
```

Apply and remember (CPU list is validated against the local CPU count):

```sh
wineasio-ctl set-irq-affinity 0   # saves irq_cpus=0 and applies now
wineasio-ctl set audio_cpu 1      # driver pins the audio thread on next Start
wineasio-ctl irqs                 # show IRQ -> affinity
wineasio-ctl apply-irq            # re-apply saved irq_cpus (e.g. after boot)
```

Directly as root: `wineasio-admin apply-usb-audio-irq 0` or
`wineasio-admin set-irq-affinity 48 0`. The control panel has the same fields
on its CPU/system page; `wineasio-admin` is called through `pkexec`.

The driver applies the configured settings automatically when an ASIO stream
starts (before PCM setup): it spawns `wineasio-ctl apply-tuning` detached (no
wait, stdio to /dev/null), so playback start stays fast. The helper reads
`governor`, `rt_throttle`, `irq_thread_priority`, `irq_cpus` and
`cstate_max_latency` from `settings.conf` and only uses `sudo -n`; empty or
negative values are skipped. Results are appended to
`~/.config/wineasio/tuning.log`, the last result is in
`tuning-status.json`, and failed steps trigger a `notify-send` desktop
notification (best effort). Check with `wineasio-ctl tuning-status`; a manual
run is `wineasio-ctl apply-tuning` (for example when starting Foobar through
a wrapper script). Nothing is installed as a boot unit.

The topology (SMT sibling, shared L3, CPPC rating where the firmware exposes
it) can be read from:

```sh
cat /sys/devices/system/cpu/cpu0/topology/thread_siblings_list
cat /sys/devices/system/cpu/cpu0/cache/index3/shared_cpu_list
grep . /sys/devices/system/cpu/cpu*/acpi_cppc/highest_perf
```

CPU numbering does not encode physical topology, and which CPU is "better"
depends on the machine: SMT siblings, CCD/L3 grouping and CPPC scores all
vary. The reference machine's starting point is `irq_cpus=0` with
`audio_cpu` on a different physical core; that is not a universal rule.

IRQ affinity is a runtime setting: the kernel resets it on reboot while
`irq_cpus` stays in `settings.conf`. It is applied automatically at the next
ASIO Start; `wineasio-ctl apply-irq` does it manually. A boot-time helper is
optional and not installed by default, for example:

```text
# /etc/systemd/system/wineasio-irq.service
[Unit]
Description=Pin WineASIO USB audio xHCI IRQ
After=multi-user.target

[Service]
Type=oneshot
ExecStart=/home/USER/.config/wineasio/bin/wineasio-admin apply-usb-audio-irq 0

[Install]
WantedBy=multi-user.target
```

Run it after the device is connected (at boot or after hotplug). Verify with
`grep xhci /proc/interrupts` (only the pinned CPU's column should increase)
and `cat /proc/irq/<N>/smp_affinity_list`.

## C-state latency limit

`cstates` lists the cpuidle states with their exit latency (microseconds) and
disable flag:

```sh
wineasio-admin cstates
# state0	POLL	0	0
# state1	C1	1	0
# state2	C2	18	0
# state3	C3	350	0
```

`cstate_max_latency` in `settings.conf` (`-1` = no limit, all states enabled,
the default) disables every cpuidle state whose exit latency is above the
value on all CPUs. Applying `-1` re-enables all states:

```sh
wineasio-ctl set-cstate-limit 20   # save and apply now
wineasio-ctl apply-cstates         # re-apply the saved value (e.g. after boot)
wineasio-admin reset-cstates       # re-enable all states
```

The reference machine's starting point is `cstate_max_latency=20`: C1 (1 µs)
and C2 (18 µs) stay enabled, C3 (350 µs) is disabled. This is a runtime
setting; the kernel resets it on reboot and the value stays in
`settings.conf`; it is applied again at the next ASIO Start (or manually with
`wineasio-ctl apply-cstates`). `/dev/cpu_dma_latency` (PM QoS) is an alternative mechanism:
a process opens it, writes a latency in microseconds, and keeps the fd open.

CPU governor, C-state, and CPU-affinity changes are measurable trade-offs: change one item at a time and keep the previous values for rollback. Results can vary with CPU model, firmware/boost behavior, motherboard/power delivery, USB controller, and possibly CPU clock generation or oscillator behavior.

## Verification

```sh
ps -eLo pid,tid,comm,cls,rtprio,ni,psr | grep -E 'ASIOhost|wineasio'
# expected: one FF thread at rtprio 80

cyclictest -p 80 -i 1000 -m -n   # if rt-tests is installed
```

The WineASIO ALSA backend reports xrun counts at Stop. Check both the test host
and real playback with the same sample rate, format, and listening level.
