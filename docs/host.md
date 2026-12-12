# Host software: build, test, use

Everything here builds and runs without hardware: an in-process mock (`transport=mock`) and a UDP
device simulator (`kc705-sim`) model the FPGA and the kc705-cfgd firmware from the same register
map and protocol the real image uses.

## Build (Ubuntu 22.04 / 24.04)

```sh
sudo apt install build-essential cmake ninja-build python3-yaml python3-pytest \
                 libsoapysdr-dev soapysdr-tools libgtest-dev
cmake -S . -B build -G Ninja
ninja -C build
(cd build && ctest)                          # 42 C++ tests
python3 -m pytest tools/kc705ctl/tests       # kc705ctl against kc705-sim
sudo ninja -C build install                  # SoapySDR module + kc705-sim
pip install ./tools/kc705ctl                 # kc705ctl command
```

To use the module without installing: `export SOAPY_SDR_PLUGIN_PATH=$PWD/build`.

## Device arguments (`driver=kc705,...`)

| Key | Values | Meaning |
|---|---|---|
| `transport` | `pcie`, `sfp`, `mock`, `auto` (default) | Data/control path. Same application code for all. |
| `dev` | `/dev/xdma0` | XDMA device prefix (PCIe) |
| `addr` | `192.168.10.2` | FPGA IP (SFP) |
| `ctrl_port`, `data_port` | 49705, 49706 | UDP ports (SFP / simulator) |
| `profile` | `tx245_orx245`, `tx491_orx491` | Talise profile to load at open (122.88 and 307.2 MSPS do not fit the JESD lane-rate limits) |
| `link` | `pcie:2:4`, `sfp:10000` | Override host link detection (see "Host link limits") |
| `use_case` | see below | Use case preset, applied at open (re-initialises the radio) |
| `orx_input` | `ORX1`, `ORX2` | ORx input of the single ORx path, applied at open |
| `format` | `sc16` (default), `sc12` | Wire format. sc12 is only an explicit choice; a link that is too slow is handled by FPGA rate conversion instead |
| `clock_source` | `internal`, `external` | 10 MHz reference |
| `time_source` | `internal`, `pps` | PPS for timestamps |
| `force` | `1` | Open even if the other transport is streaming |
| `rx_bufs` | 32 (default), `0` | PCIe: ORx reads kept in flight by a receive thread (0: read only inside readStream). Works with the XDMA driver in interrupt or `poll_mode=1` |
| `rx_rt_prio` | 50 (default), 1-99, `0` | PCIe: SCHED_FIFO priority of the receive thread, used when permitted (root, CAP_SYS_NICE or an `rtprio` limit), otherwise normal scheduling with a one-line note on stderr |
| `rx_cpu` | core number | PCIe: pin the receive thread to this CPU core (default: not pinned) |
| `tx_inflight` | 16 (default), `0` | PCIe: Tx packets queued on the H2C DMA engine at once through kernel AIO, so the engine does not idle between packets (0, or a driver without AIO: one blocking write per packet). Measured on the board at x2: 16 in flight gives 0 underflows at 983 MB/s, one at a time 76-227 per 10 s |
| `tx_rt_prio`, `tx_cpu` | 0 / not pinned (default) | PCIe: SCHED_FIFO priority (1-99) and CPU core applied to the application thread that calls writeStream, on its first send. Off by default because it changes the caller's own thread; falls back to normal scheduling with a note on stderr |
| `dma_payload` | 65504 (default) | PCIe: ORx payload bytes per packet, capped at 65504 (one 64 KB C2H descriptor) |
| mock only: `realtime`, `speed`, `noise_dbfs`, `tone_dbfs`, `tone_hz`, `num_orx` | | Simulation knobs; mock defaults to the 1.92 MSPS `sim_1m92` profile in real time |

TX channels 0/1 are Tx1/Tx2. There is **one RX channel**: the AD9378-2 has two ORx inputs but only one
ORx path runs at a time (Talise User Guide v4.11, p.7 and p.262). The input is the RX antenna,
`ORX1` or `ORX2` (`setAntenna`, `kc705ctl orx-input 1|2`). Up to 200 MHz ORx bandwidth (`tx245_orx245`)
it switches live; above that (`tx491_orx491`, 450 MHz) the input is fixed at init (p.222), so changing
it re-initialises the radio and is refused while streams are open. RX gain and IQ-tracking settings
apply to the selected input. Tx tracking calibrations only run while the ORx enable is low, so a
continuously running ORx stream pauses them (p.113).

## Use case presets

The `use_case` setting (a drop-down in Soapy GUIs, `kc705ctl use-case list|info|set`) sets the channel
enables, the ORx LO source, the calibration masks and a recommended profile in one step. Setting it
re-initialises the radio (steps 2-8), so close streams first. Table and sources: `firmware/kc705-cfgd/src/use_case.c`.

| Preset | Tx | ORx | ORx LO | Profile | Tracking cals |
|---|---|---|---|---|---|
| `dpd_2t1r` (boot default) | Tx1+Tx2 | on | Tx LO (RF PLL) | `tx491_orx491` | all |
| `fdd_2t1r_split` | Tx1+Tx2 | on | AUX PLL, own frequency | `tx245_orx245` | ORx QEC only |
| `lp_1t1r` | Tx1 | on | Tx LO | `tx245_orx245` | Tx1 + ORx |
| `orx_only` | off | on | Tx LO | `tx245_orx245` | ORx QEC |
| `tx_only` | Tx1 | off | - | `tx245_orx245` | none |

Limits: in `dpd_2t1r` at 491.52 MSPS only one ORx input works, so two Tx need an external switch into it.
In `fdd_2t1r_split` the AUX LO is set with the radio off. The Talise comms protocol (p.6) gives
300 MHz to 4.2 GHz for TALISE_setRfPllFrequency, narrower than the datasheet LO range, so check the AUX
range in TES before relying on it, and Tx LOL / QEC tracking are off because the ARM needs the ORx and the AUX LO for them. Without an
ORx (`tx_only`) there is no Tx tracking at all. `kc705ctl lo --aux` and Soapy RX tuning only reach the AUX LO
in `fdd_2t1r_split`.

## Host link limits

At open the driver works out how much sample data the host link carries per direction:

* PCIe: negotiated generation and width from `/sys/class/xdma/xdma0_user/device/current_link_{speed,width}`
  (KC705 is Gen2; a x4 slot halves the rate). 500 MB/s per Gen2 lane, times 0.8 for XDMA overhead:
  x8 = 3.2 GB/s, x4 = 1.6 GB/s.
* SFP: speed of the host NIC that routes to the FPGA IP (`/sys/class/net/<if>/speed`), capped at 10 Gb/s,
  less Ethernet / IP / UDP / packet headers: about 1.24 GB/s at 10G.
* If it cannot be read it assumes the maximum (Gen2 x8 or 10G) and says "(assumed)"; `link=` overrides it.

A continuous stream needs host rate x channels x 4 bytes (sc16) or 3 bytes (sc12). When the profile rate is
too fast for the link, the converters and JESD stay at the profile rate and the **FPGA changes the host rate**:
Tx interpolation and ORx decimation by 2, 4 or 8 (cascaded halfbands, see below). The wire format stays sc16;
sc12 is only used when the application asks for it (`wire_format=sc12` stream arg).

* `listSampleRates` gives every profile rate / 1, 2, 4, 8. `setSampleRate(dir, r)` sets the factor for that
  direction only; it loads another profile (JESD re-link) only when the active one cannot reach `r`.
  `getBandwidth` is the profile bandwidth, limited to 0.8 x host rate when the FPGA resamples.
* `setupStream` refuses a stream that does not fit and names the rate that would, e.g. "Set the sample rate to
  122.88 MSPS (FPGA interpolation by 2)".
* Use case and profile options are labelled "(stream <= X MSPS)" when only a resampled rate streams, or
  "(burst only on ...)" when none does (Soapy has no greyed-out state). `readSetting("stream_rates")` lists the
  host rates that stream now per direction. The sensor `link_capacity` reports MB/s.
* DDR3 burst playback and capture always run at the profile rate; the link is only used to load and read back
  the buffers.
* `kc705ctl link` prints the use case x profile table, `kc705ctl rate --tx N --orx N` sets the factors,
  `kc705ctl --link pcie:2:4 ...` overrides detection.

Highest continuous sc16 host rate in MSPS (/N = FPGA factor; 1T1R also covers 1R and 1T):

| Link | 2T1R 245.76 | 1T1R 245.76 | 2T1R 491.52 | 1T1R 491.52 |
|---|---|---|---|---|
| PCIe Gen2 x8 (3.2 GB/s) | 245.76 | 245.76 | 245.76 (/2) | 491.52 |
| PCIe Gen2 x4 (1.6 GB/s) | 122.88 (/2) | 245.76 | 122.88 (/4) | 245.76 (/2) |
| 10GbE (1.24 GB/s) | 122.88 (/2) | 245.76 | 122.88 (/4) | 245.76 (/2) |
| 1GbE NIC (0.12 GB/s) | burst only | 30.72 (/8) | burst only | burst only |

### FPGA rate conversion

`SYS.CAPS.RESAMP` says the image has it. `TX.INTERP.LOG2` and `ORX.DECIM.LOG2` (0 to 3) set the factors; write
them with the streams stopped (Soapy refuses a rate change while a stream is open).

* Each stage is a 39-tap halfband (10 distinct coefficients, 18-bit). Passband 0 to 0.4 x output rate:
  ripple 0.006 dB; stopband from 0.6 x output rate: -68 dB. Simulated: decimator gain error under 0.005 dB
  and alias rejection about 70 dB; interpolator images -70 to -110 dBc.
* Decimation carries one ORx stream (the AD9378-2 has one ORx path at a time anyway).
* Timestamps stay in profile-rate ticks: consecutive host samples are N ticks apart, and the FPGA corrects
  the ORx stamps and the Tx start time for the filter delay. ORx stamps are exact (the sample's time at the
  ADC). With interpolation the filter delays are odd, so a Tx word stamped T (a multiple of the word size
  in ticks) reaches the DAC at T + 1; decimated ORx words start on stamps 1 mod 4N, the same grid, so the
  digital loopback lines up sample for sample. The decimation and interpolation phases are locked to the
  time counter, so this holds after any rate change or re-arm. DDR3 burst play + capture starts the capture
  at the first played sample's exact DAC time. Checked in simulation: `test_resample_loopback`,
  `test_burst_align` (test_dp_core.py).

Tx and ORx share the RF PLL, so tuning one direction tunes both (except in `fdd_2t1r_split`, where RX
tunes the AUX LO). Sample rate sets the FPGA factor, or selects a profile (and re-links JESD) when needed. TX gain is minus the attenuation (0.05 dB steps); RX gain maps to the ORx gain table index.

### ORx buffering and overflow indicators

When the host does not take ORx data fast enough, samples queue in the FPGA, then whole packets are dropped:

| Where | Size | Level / high-water mark |
|---|---|---|
| ORx payload FIFO (device clock → packet clock) | 512 KB (7 packets of 64 KB) | `ORX.FIFO_LEVEL`, `ORX.FIFO_HWM` |
| PCIe C2H FIFO (packet clock → XDMA) | 64 KB | `XPORT.C2H_LEVEL`, `XPORT.C2H_HWM` |
| Host: libkc705 receive thread | `rx_bufs` x 64 KB (2 MB) | |

At each packet start the FPGA checks that the payload FIFO can take the whole packet; if not, the packet
is dropped: `seq` still advances, the next kept packet has `DISCONT` (readStream returns
SOAPY_SDR_OVERFLOW), `ORX.OVERFLOWS` counts dropped packets, `ORX.LOST_SAMPS` the samples per channel in
them, and `ORX.STATUS.OVF` stays set until `ORX.OVERFLOWS` is cleared. The high-water marks restart from
the current level when written. A DDR3 ring buffer in front of the C2H FIFO (seconds of buffering) is
planned.

### Real-time scheduling (rx_rt_prio, tx_rt_prio)

`rx_rt_prio` (on by default, 50) and `tx_rt_prio` (off by default) only take effect when the process may
use SCHED_FIFO; otherwise libkc705 prints a one-line note on stderr and runs the thread normally. Without
it, a busy host lets the ORx FIFO fill: at ORX.DECIM /2 `ORX.FIFO_HWM` reached 91% of 512 KB in 30 s on
the bench with the receive thread at normal priority. Grant it one of these ways:

* Per user, with an rtprio limit (needs a new login):
  ```sh
  echo "$USER - rtprio 95" | sudo tee /etc/security/limits.d/99-kc705.conf
  ulimit -r                      # after logging in again: 95
  ```
  `tx_cpu` / `rx_cpu` pinning and the AIO buffers' `mlock` also like `memlock unlimited` in the same file.
* Per program, with a file capability (lost when the binary is rebuilt or replaced):
  ```sh
  sudo setcap cap_sys_nice+ep "$(readlink -f "$(which SoapySDRUtil)")"   # or your own application
  ```
  A capability on a Python interpreter applies to every script it runs; prefer the limits file there.
* Under systemd: `LimitRTPRIO=95` (and `LimitMEMLOCK=infinity`) in the service unit.

Check: the note on stderr disappears, and `ps -eLo pid,tid,cls,rtprio,comm | grep FF` lists the thread.

Do **not** give the XDMA driver's own threads real-time priority. With `insmod xdma.ko poll_mode=1` the
driver completes transfers in kernel threads (`cmpl_status_th*`); set to SCHED_FIFO they spin, the
kernel's RT throttling (`kernel.sched_rt_runtime_us`, 950 ms per second) then stops them for 50 ms every
second, and Tx underflows about once a second (seen on the bench at x2). Leave them at normal priority;
Tx at x2 is then clean except for one underflow at start-up, before the FIFO fills.

## Try it without hardware

```sh
SoapySDRUtil --probe="driver=kc705,transport=mock"
SoapySDRUtil --args="driver=kc705,transport=mock" --rate=1.92e6 --channels="0"

build/kc705-sim &                      # pretends to be a board on 127.0.0.1:49705
SoapySDRUtil --find="driver=kc705,addr=127.0.0.1"
kc705ctl --addr 127.0.0.1 status
kc705ctl --addr 127.0.0.1 lo 2.4G
```

### Gqrx (IQ mode)

Device string in Gqrx's "Device string" field (gr-osmosdr Soapy source):

```
soapy=0,driver=kc705,transport=mock
soapy=0,driver=kc705,transport=sfp,addr=192.168.10.2,profile=tx245_orx245,orx_input=ORX1
```

Set Gqrx's input rate to the profile rate (1.92 MSPS for the mock, 245.76 MSPS for `tx245_orx245`).
The mock shows a CW tone at 2400.25 MHz when tuned near it. A real-time GUI cannot keep up with
245.76 MSPS on most PCs; a decimating FPGA profile or the planned FPGA FFT spectrum mode
(`rx_mode=spectrum`, needs an image with `SYS.CAPS.FFT`) is the route for wide-band displays.

### 10GbE network setup

The FPGA UDP stack has no gateway: the host NIC must be on the FPGA's subnet (`XPORT.IP_ADDR` /
`XPORT.NETMASK`, default 192.168.10.2/24), e.g. `sudo ip addr add 192.168.10.1/24 dev enp1s0`,
MTU 9000. DISCOVER is answered on broadcast or on the FPGA's own IP.

## Burst mode (DDR3)

Waveform and capture lengths are padded with zeros to multiples of 64 bytes (FPGA burst engine).

From SoapySDR (any language binding):

```python
dev.writeSetting("burst_channels", "0,1")
dev.writeSetting("burst_load", "/path/wave.cs16")   # channel-interleaved int16 I/Q (.cf32 also accepted)
dev.writeSetting("burst_capture_len", "100000")      # ORx samples per channel
dev.writeSetting("burst_trigger", "now")             # or a hardware time in ns
dev.writeSetting("burst_capture", "/path/cap.cs16")  # read back
```

From the command line:

```sh
kc705ctl burst load wave.cs16 --chans 0,1
kc705ctl burst arm --capture 100000 [--trig TICKS] [--repeat N]
kc705ctl burst wait
kc705ctl burst readback cap.cs16
```

## kc705ctl

`kc705ctl [--addr IP | --pcie /dev/xdma0] [--json] COMMAND`. Commands: `discover`, `info`, `status [--watch S]`,
`reg read|write|dump`, `init [--profile]`, `reset`, `profile list|info|load`, `lo [FREQ] [--aux]`,
`tx-atten CH [DB]`, `orx-gain CH [INDEX]`, `ranges`, `cal names|init-mask|run|status|track` (see below), `jesd status|prbs|relink|eyescan`,
`temp`, `clk status|select`, `gpio`, `transport`, `time get|set [--pps]`, `burst ...`.
`status` reads `SYS.RADIO_STATE` directly, so it shows the bring-up step and error code even when the
firmware does not answer RPC.

### Calibration options (`kc705ctl cal`)

Masks: hex, or Talise cal names joined by `,`; `+name` / `~name` add to / remove from the current mask;
`none`, `all`, `default`. `kc705ctl cal names` lists them.

```
kc705ctl cal init-mask                       # init cals for the next init / profile load
kc705ctl cal init-mask ~txlolint~txqec       # leave Tx LOL / QEC out of the next init
kc705ctl cal init-mask default               # back to the use case default
kc705ctl cal run txqec,txlolint,orxqec       # manual one-shot cal now (radio paused, then restored)
kc705ctl cal track tx1qec,tx1lol,orx1qec     # online tracking on
kc705ctl cal track --window-ms 2000 --windows 5   # ORx-off windows so Tx QEC / LOL tracking runs
kc705ctl cal status                          # init cal result + per tracking cal error / % / metric / iterations
kc705ctl cal track none                      # tracking off
```

RPC: CAL_INIT_MASK_SET / GET, CAL_RUN, CAL_STATUS, TRACK_CAL_ENABLE / GET, TRACK_CAL_STATUS,
TRACK_CAL_RUN_WINDOW (`docs/regmap/rpc.yaml`). The real cfgd Talise backend is still to be written; the
same steps are proven on the board with the jesd-bringup console (`docs/calibration.md`).

## Layout of libkc705 (reused by a future UHD driver)

| File | Role |
|---|---|
| `Transport.hpp` | `Transport` (registers + packet links), PCIe / UDP / mock factories, discovery |
| `Stream.hpp` | `RxStream` / `TxStream`: framing, seq checks, timestamps, SOB/EOB, overflow, staging |
| `Convert.hpp` | sc16 / sc12 wire <-> CF32 / CS16 / CS12 host buffers |
| `RpcClient.hpp` | kc705-cfgd mailbox RPC, jobs |
| `Burst.hpp` | DDR3 burst load / arm / readback |
| `Device.hpp` | Open + version checks + transport claim, time, stream factories |

## Known gaps (to do with hardware)

* PCIe path is tested only for register mmap; C2H/H2C need the XDMA driver and a real image.
* UDP receive uses one `recv` per packet; switch to `recvmmsg` and pinned stream threads for 10GbE line rate.
* Conversions are scalar C++ (auto-vectorised); add AVX2 kernels when profiling on the target PC.
* `radio_talise.c` (the real firmware backend on MicroBlaze) is not written yet; see `firmware/kc705-cfgd/README.md`.

## kc705-gui（C++ Qt 配置工具）

`kc705-gui` 构建在 libkc705 之上（Qt 6 或 Qt 5 Widgets，`apt install qt6-base-dev`；没装 Qt 时 CMake 跳过它）。

```
build/kc705-gui                         # 默认 transport=pcie
build/kc705-gui transport=sfp,addr=192.168.10.2
build/kc705-gui transport=mock          # 仿真板，不需要硬件
```

所有设备调用都放在一个工作线程里跑，INIT、校准这类长 job 不会卡住界面。选项卡：

| 选项卡 | 内容 |
|---|---|
| 状态 | step / ready / 错误、LO 锁定、JESD、温度、固件 / API / ARM 版本、FW_HEARTBEAT、采样率；INIT（带步骤进度条）、RELINK、RESET |
| 射频 LO / 增益 | RF / AUX LO 设置并读回；Tx1/Tx2 衰减；ORx 输入切换；ORx 增益索引；GET_RANGES |
| Profile / Use case | profile 列表、信息、加载；use case 预设信息和应用 |
| 校准 | init 校准掩码（逐位勾选）、设为 INIT 掩码 / 立即运行；tracking 掩码；逐项 TRACK_CAL_STATUS 表；ORx-off 窗口 |
| JESD | JESD_STATUS 解码（FPGA 状态、deframer 0x86 检查、framer）、RELINK、PRBS |
| 采集 / 频谱 | burst 引擎采集到 DDR3 并读回（ORX.SRC、抽取、样点数），Blackman-Harris + Welch 频谱 / 时域 I/Q，保存 .cf32 |
| 寄存器 | 任意 FPGA 寄存器读写（写完自动读回） |
| BIST | 按 `docs/handover/bist-debug-plan.md` 预留 P0 / P1 / P2 选项，后端完成前全部禁用 |

`kc705-gui transport=mock --shots DIR` 会自动跑一遍：连接、INIT、设置 LO、采集，然后把每个选项卡截图存到 DIR。ctest 里的 `kc705_gui_selftest` 用的就是这个模式。
