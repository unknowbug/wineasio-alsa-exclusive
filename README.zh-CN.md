# WineASIO ALSA Exclusive

面向 Wine 11 PE + unixlib 架构的独立 WineASIO 分支，核心是**直接 ALSA 硬件后端**。

Windows 侧仍然是 `wineasio64.dll`；Unix 侧通过 `snd_pcm_open()` 直接打开 ALSA
`hw:` 设备。音频路径没有 JACK 服务器，也不经过 PipeWire-JACK。`SetSampleRate()`
直接重新配置 ALSA `hw_params`；可选的 `pw-reserve` 只负责请求
PipeWire/WirePlumber 释放设备，不携带、不处理音频样本。

本仓库是从 [`giang17/wineasio`](https://github.com/giang17/wineasio) v1.6.3 的
Wine 11 PE/unixlib 工作中抽取出的干净版本（其本身基于
[WineASIO](https://github.com/wineasio/wineasio)）；独立构建中移除了
JACK/PipeWire-JACK 后端，并继续加入了直接 ALSA hw、可选 BlueALSA 蓝牙后端、
运行时设置和控制面板。

英文说明：[README.md](README.md)

## 项目与文档

- 本仓库：[unknowbug/wineasio-alsa-exclusive](https://github.com/unknowbug/wineasio-alsa-exclusive)
- 控制面板与运行时设置：[docs/CONTROL_PANEL.md](docs/CONTROL_PANEL.md)
- 蓝牙 / BlueALSA：[docs/BLUETOOTH.md](docs/BLUETOOTH.md)
- 系统调优：[docs/SYSTEM_TUNING.md](docs/SYSTEM_TUNING.md)
- 上游 Wine 11 PE/unixlib 工作：[giang17/wineasio](https://github.com/giang17/wineasio)
- BlueALSA 上游：[arkq/bluez-alsa](https://github.com/arkq/bluez-alsa)
- 原始 WineASIO：[wineasio/wineasio](https://github.com/wineasio/wineasio)

## 音频路径

```text
Foobar2000 / ASIO host
  -> foo_out_asio
  -> wineasio64.dll (PE ASIO COM)
  -> wineasio64.so (Wine unixlib)
  -> snd_pcm_open("hw:CARD=...,DEV=0")
  -> ALSA hardware
```

蓝牙使用独立的 BlueALSA 路径：

```text
Foobar2000 / ASIO host
  -> foo_out_asio
  -> wineasio64.dll
  -> wineasio64.so
  -> snd_pcm_open("bluealsa:DEV=<MAC>,PROFILE=a2dp")
  -> BlueALSA -> BlueZ -> A2DP
```

蓝牙路径仍经过 A2DP 编解码和 BlueZ，不是位完美路径；它的目标是提供接近
Windows 蓝牙端点上 WASAPI Exclusive 的“独占端点”行为，而不是绕过蓝牙协议栈。

## 设备发现与配置

`scripts/enumerate-alsa-devices.sh` 从 `/proc/asound` 枚举 ALSA 播放设备：

- 默认只列出 USB-Audio 卡；
- `--all` 列出所有带 playback PCM 的卡；
- 同时尝试枚举已配对、支持 A2DP 的蓝牙设备（需要 `bluealsa-cli` 和
  `bluetoothctl`）。

脚本写入：

```text
HKLM\Software\WineASIO\Devices\<slot>
    Name         设备名
    Description  友好的 ASIO 名称
    Device       hw:CARD=...,DEV=... 或 bluealsa:DEV=<MAC>,PROFILE=a2dp
```

`asio_pe.c` 暴露 8 个固定槽位 CLSID，以及标准的 `WineASIO` 入口。稳定的
`card:device -> slot` 映射保存在
`${XDG_CONFIG_HOME:-$HOME/.config}/wineasio/slots.conf`，所以设备拔插后可以保持
原槽位。ASIO 注册表键名是 `WineASIO` 和 `WineASIO 1` ... `WineASIO 8`，
ASIO 宿主里显示的是带实际设备名的描述。

标准 `WineASIO` 入口跟随系统默认 sink。后端先通过 `pactl` 读取运行时默认
sink，再用枚举脚本生成的 `pipewire-sink-map.conf` 映射到 ALSA 设备；
`pactl` 不可用时退回到 WirePlumber `default-nodes` 状态文件。默认 sink 是
`bluez_output.*` 时，会映射到对应的 BlueALSA PCM
（`bluealsa:DEV=<MAC>,PROFILE=a2dp`），而不是共享的 ALSA `default`。

蓝牙是可选后端。设置 `WINEASIO_BLUETOOTH=1` 后，`scripts/register-wineasio.sh`
会安装 `wineasio-btctl` helper，并启用可回滚的 WirePlumber split 配置。
生命周期、 grace、权限和限制见 [docs/BLUETOOTH.md](docs/BLUETOOTH.md)。

## 控制面板

`wineasio-panel` 是 GTK3 桌面控制面板；Foobar 的 ASIO **Control Panel**
按钮会启动它。`wineasio-ctl` 是对应的命令行工具。两者编辑
`~/.config/wineasio/settings.conf`，可控制：

- 有线/蓝牙首选 period 帧数、period 数；
- 音频线程 RT 优先级（0 为关闭）；
- 音频线程绑核（`audio_cpu`，-1 为不限）；
- xHCI IRQ 亲和性（`irq_cpus`）和 C-state 延迟上限（`cstate_max_latency`，
  -1 为不管理）；
- 蓝牙固定采样率；
- 蓝牙 Stop 后的交接 grace。

CPU / 系统页（需 root）显示当前 governor、`sched_rt_runtime_us`、USB 音频
xHCI IRQ 的亲和性、cpuidle 状态和 IRQ 线程优先级，通过 `pkexec` 调用窄权限的
`wineasio-admin` helper 应用修改；未以 root 运行时该页控件会置灰并提示。已配置的 IRQ 亲和性与 C-state 上限还会在每次 ASIO 流启动时自动
应用（不安装开机自启单元）。详见
[docs/CONTROL_PANEL.md](docs/CONTROL_PANEL.md) 和
[docs/SYSTEM_TUNING.md](docs/SYSTEM_TUNING.md)。

从旧版本升级时（旧的硬编码 `WineASIO XMOS` / `WineASIO Behringer` 键），
在 ASIO 宿主里重新选择一次设备。新插拔设备需要重新运行
`scripts/register-wineasio.sh` 并重启宿主；正在使用的设备在丢失后会在下一次
`Start` 时重新打开。

## 已验证行为

- XMOS USB Audio 2.0：`S32_LE`、`44100`、`192000` 已验证；ALSA `hw_params`
  显示请求的采样率，流正常运行。
- PCM2902 / Behringer：`S16_LE`、`48000` 已验证；`CanSampleRate(192000)` 和
  `SetSampleRate(192000)` 返回 `ASE_NoClock`。
- `Stop -> SetSampleRate -> Start` 在 `44100/192000/44100/48000` 间循环，
  实测 `Start` 约 0 ms。
- 音频线程在有权限时请求 `SCHED_FIFO`（默认 80，可通过设置修改）；PE 回调
  线程保持 nice -10。音频缓冲做了 `mlock` 和预触页；`snd_pcm_sw_params` 使用
  `avail_min=period`、`start_threshold=buffer-period`；`Stop` 时报告非零
  xrun 计数。
- ASIO 流持有设备期间，`org.freedesktop.ReserveDevice1.AudioN` 由
  `pw-reserve` 持有，卡从 PipeWire 消失；驱动退出后 WirePlumber 重新接管。
- 动态注册：当前机器上 XMOS 和 PCM2902 被枚举为槽位 1/2；ASIO 键为
  `WineASIO 1` / `WineASIO 2`，描述包含设备名。
- 默认 sink 映射验证过 WirePlumber state + 生成的 sink map，以及 `pactl`
  不可用时的回退路径。
- 设备丢失会设置 `device_lost`；`Stop` 关闭 PCM 并释放预留，下一次 `Start`
  重新打开并重新预留。`GetErrorMessage` 返回具体错误信息。
- BlueALSA 蓝牙（实验性）：Shure BT2 验证为 `S16_LE`、SBC，第二个客户端
  得到 `EBUSY`。端点固定为 `WINEASIO_BT_RATE`（默认 `44100`；setup 脚本会写入
  `--a2dp-force-audio-cd`）；驱动不做重采样，其他采样率请在 Foobar DSP 中
  重采样。grace 内的 `Stop`/`Start` 复用 A2DP 传输；长时间空闲或进程退出
  会把设备交还 WirePlumber。
- ASIO `ControlPanel()` 会启动 `wineasio-panel`；`wineasio-ctl` 可读写
  `settings.conf`；`period_frames=512` 已验证 `buf=512`，`rt_priority=70`
  已验证线程为 `FF 70`。

## 可选的逐机调优：CPU governor

CPU 频率策略是**逐机听感测试**，不是正确性规则。对比 governor 时保持
realtime 调度设置不变。

开发机（Ryzen 9 7845HX、XMOS USB Audio 2.0 和参考负反馈放大系统）在
realtime 线程与 `sw_params` 调整之后，更偏好 `powersave` 而非 `performance`。
更高频率/功耗状态带来了偏硬的“数码”观感；`powersave` 保持了同样的线程
调度，但整体更自然。这只是一个数据点。

结果会随 CPU 型号、固件/boost 行为、主板和供电、USB 控制器，以及可能的
CPU 时钟/晶振行为大幅变化。请在自己的系统上验证：

- 保持采样率、样本格式、输出电平和听音音量不变；
- 用多首曲目比较，包括安静段落和密集瞬态；
- 尽量做同声压盲听 A/B；
- 一次只改一个变量，并记录 CPU 型号、内核、governor 和采样率。

运行时命令：

```sh
# 测试 powersave
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo powersave | sudo tee "$f" >/dev/null
done

# 对比 performance
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo performance | sudo tee "$f" >/dev/null
done
```

governor 控制的是 CPU 频率/电压/功耗，不是线程优先级、采样率或样本数据。
任何听感差异都属于供电/噪声/时序环境，需要在具体系统上判断。**先相信自己的
耳朵。**

## 限制

- 仅立体声播放（`2` 输出、`0` 输入）。
- 首选 ALSA period 为 256 帧、4 个 period；可在 `settings.conf` 中修改
  `period_frames` / `periods`。后端会回退到设备支持的最近值，并向 ASIO 宿主
  报告实际值。BlueALSA 受 10 ms 最小周期限制（44.1k 通常为 441 帧）。
- ASIO 样本类型是 `Int32LSB`；Unix 侧会把 int32 转换为设备支持的最高格式，
  顺序为 `S32_LE`、`S24_3LE`、`S24_LE`、`S16_LE`。没有重采样、混音、音量处理
  或 dither。
- 蓝牙路径仍是有损 A2DP；不是位完美，也不是 USB 级硬件独占。
- 测试目标是 Linux x86_64、Wine 11 PE-only/WoW64 布局。
- `pw-reserve` 在构建时是可选的。没有它时，只要 PipeWire/WirePlumber 已经
  释放了卡，直接 `hw:` 访问仍可工作；否则 open 会返回 `EBUSY`。
- 新插拔有线卡需要重新运行枚举/注册脚本并重启宿主。正在使用的设备在
  丢失后会在下一次 `Start` 重新打开。
- Wine 11.0 的 bug 59329（`std::rethrow_exception`）会在 Foobar2000 的播放错误路径上造成崩溃；设置 `WINEDLLOVERRIDES="MSVCP140=n"` 使用应用目录里的原生 MSVCP140，或换用包含修复的 Wine。
- BlueALSA helper 原型通过 `sudo -n systemctl` 管理系统服务；控制面板的系统
  页通过 `pkexec` 调用 `wineasio-admin`。生产安装可以替换为 system service
  或更窄的 polkit 规则。

## 构建

依赖：

- Wine 11 安装（包含 `winebuild`）；
- Wine SDK 头文件，包含 `ntstatus.h` 和 `wine/unixlib.h`；
- `x86_64-w64-mingw32-gcc`、`gcc`；
- `libasound2-dev`（ALSA 头文件和 `libasound`）；
- 可选：`pw-reserve`、`pactl`（PipeWire 工具）；
- 可选蓝牙：`bluez-alsa-utils`、`libasound2-plugin-bluez`、`bluetoothctl`；
- 可选控制面板：`python3`、`python3-gi`（GTK3）、`pkexec`/polkit。

```sh
export WINE_PREFIX=/path/to/wine
export WINE_SDK_INCLUDE=/path/to/wine-sdk-headers
bash scripts/build-wine11.sh
```

构建产物：

```text
dist/lib/wine/x86_64-windows/wineasio64.dll
dist/lib/wine/x86_64-unix/wineasio64.so
```

注册到 prefix：

```sh
WINEPREFIX=/path/to/prefix bash scripts/register-wineasio.sh
```

注册脚本会先运行 `scripts/enumerate-alsa-devices.sh`，再执行 `regsvr32`。
需要包含非 USB ALSA 卡时设置 `WINEASIO_ENUMERATE_ALL=1`；需要蓝牙时设置
`WINEASIO_BLUETOOTH=1`，这会安装控制 helper 并启用 WirePlumber split。

运行应用时加载构建产物：

```sh
export WINEPREFIX=/path/to/prefix
export WINEDLLPATH="$PWD/dist/lib/wine"
```

在宿主里选择 ASIO 输出插件，然后选择描述中带目标设备名的条目（例如
`WineASIO Driver (XMOS USB Audio 2.0)` 或 `WineASIO Driver (Bluetooth: Shure BT2)`）。
注册表槽位键名保持不变，友好描述随枚举结果变化。

## 测试

```sh
x86_64-w64-mingw32-gcc -O2 -o tests/alsa_playback_test.exe \
  tests/alsa_playback_test.c -lole32 -luuid

WINEPREFIX=/path/to/prefix \
WINEDLLPATH="$PWD/dist/lib/wine" \
WINEDEBUG=-all \
wine tests/alsa_playback_test.exe default 44100 2000
```

测试音是 -30 dBFS。RT 调度只在进程有 `RLIMIT_RTPRIO` 权限时生效，否则保持
普通优先级。realtime 限制、RT throttling、CPU/USB 电源和 IRQ 说明见
[docs/SYSTEM_TUNING.md](docs/SYSTEM_TUNING.md)。请保持测试输出衰减。

参数：

```text
alsa_playback_test.exe [default|xmos|behringer] [rate] [milliseconds] [switch]
```

`default` 使用标准 `WineASIO` 入口，在任何枚举过的系统上可用；`xmos` 和
`behringer` 是参考机器别名。`switch` 会运行
`Stop -> SetSampleRate -> Start` 多采样率循环。

## 许可证

WineASIO 库使用 LGPL-2.1；原始 GUI 许可证见 `COPYING.GUI`（GPL-2.0）。
详见 `COPYING.LIB`。

## 上游讨论

给 WineASIO 维护者的集成理由、建议接入点和开放问题见
[docs/UPSTREAM_RFC.md](docs/UPSTREAM_RFC.md)。

[![](https://img.shields.io/badge/powered_by-dsh-4D6BFE?style=flat-square&logo=deepseek&logoColor=white)](https://github.com/deepseek-ai/deepseek-harness)
