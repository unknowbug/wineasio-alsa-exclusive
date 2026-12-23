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

CPU governor, C-state, and CPU-affinity changes are measurable trade-offs: change one item at a time and keep the previous values for rollback. Results can vary with CPU model, firmware/boost behavior, motherboard/power delivery, USB controller, and possibly CPU clock generation or oscillator behavior.

As a personal listening observation across PC and non-PC audio systems,
realtime scheduling usually helps, while over-high priority can cause dropouts
or stability failures; higher CPU performance/frequency can be counterproductive.
Verify these on the specific system rather than treating them as universal rules.

## Verification

```sh
ps -eLo pid,tid,comm,cls,rtprio,ni,psr | grep -E 'ASIOhost|wineasio'
# expected: one FF thread at rtprio 80

cyclictest -p 80 -i 1000 -m -n   # if rt-tests is installed
```

The WineASIO ALSA backend reports xrun counts at Stop. Check both the test host
and real playback with the same sample rate, format, and listening level.
