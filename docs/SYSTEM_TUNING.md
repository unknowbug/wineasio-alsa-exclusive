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

Avoid `threadirqs` unless the USB IRQ thread is given a priority above the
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

The topology (SMT sibling, shared L3, CPPC rating where the firmware exposes
it) can be read from:

```sh
cat /sys/devices/system/cpu/cpu0/topology/thread_siblings_list
cat /sys/devices/system/cpu/cpu0/cache/index3/shared_cpu_list
grep . /sys/devices/system/cpu/cpu*/acpi_cppc/highest_perf
```

CPU numbering does not encode physical topology, and which CPU is "better"
depends on the machine: SMT siblings, CCD/L3 grouping and CPPC scores all
vary. The reference machine currently uses `irq_cpus=0` and `audio_cpu=1` as
its starting point; that is not a universal rule.

IRQ affinity is a runtime setting: the kernel resets it on reboot while
`irq_cpus` stays in `settings.conf`. Re-apply with `wineasio-ctl apply-irq`,
or add a boot-time helper such as:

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

CPU governor, C-state, and CPU-affinity changes are measurable trade-offs: change one item at a time and keep the previous values for rollback. Results can vary with CPU model, firmware/boost behavior, motherboard/power delivery, USB controller, and possibly CPU clock generation or oscillator behavior.

## Verification

```sh
ps -eLo pid,tid,comm,cls,rtprio,ni,psr | grep -E 'ASIOhost|wineasio'
# expected: one FF thread at rtprio 80

cyclictest -p 80 -i 1000 -m -n   # if rt-tests is installed
```

The WineASIO ALSA backend reports xrun counts at Stop. Check both the test host
and real playback with the same sample rate, format, and listening level.
