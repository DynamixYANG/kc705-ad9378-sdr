# KC705 + AD9378 BIST 与调试功能设计

2026-12-11 · Yang（状态：构思，后续 debug 时分阶段加入并上板测试）

本文设计四类功能：关键节点采集到 DDR3 并在 kc705ctl 中读回、FFT 和画图；数字环回；FPGA 与 AD9378 遥测；LO 在线重配。设计尽量复用已有部件：burst 引擎的 DDR3 采集与读回、`ORX.SRC` 源选择、`TX.INTERP` / `ORX.DECIM` 半带滤波器、kc705-cfgd 的 RPC 和 Talise API。

结论先行：

* **第 0 阶段不用重编 FPGA。** 现有的 `ORX.SRC`（JESD / 斜坡 / Tx 数字环回 / DDR3）、`ORX.DECIM` 和 burst 采集已经能覆盖 ORx JESD 口、ORx 降采样后、Tx JESD 口这三个采集点。先把 kc705ctl 的 `cap` / `fft` 和固件里的遥测、LO 在线重配、Tx NCO 做起来，下次上板就能测。
* **第 1、2 阶段的 FPGA 改动很小。** 新增 `DBG` 块（采集点选择、双点同时采集、环回源选择、数字功率计）和 `MON` 块（固件刷新的遥测镜像）。估计增加不到 4k LUT、约 4k FF、约 20 个 DSP；BRAM 只有可选的片上快照缓冲才会用到。dev_clk 上所有新增逻辑前后都打拍，只读已有的寄存输出，不往现有关键路径里插逻辑。
* **各项功能的实现位置：** Talise 能读的量（温度、衰减、增益、PLL 锁定、Tx JESD 输入功率、AuxADC）全部放在固件里实现；FPGA 只做必须在线速下完成的部分（采集点选择、环回、功率统计）。

---

## 1. 现状（PR 2 头部 69c56e3）

| 已有部件 | 位置 | 可直接用于 BIST |
|---|---|---|
| `ORX.SRC`：0 JESD ORx，1 时间斜坡，2 Tx 数字环回（`dac_bus`，插值后、送 TPL 前），3 DDR3 读回 | `kc705_dp_core.v` ORx 段 | 斜坡用于自检采集通路；SRC=2 用于检查 Tx JESD 口和插值链 |
| `ORX.DECIM` / `TX.INTERP`（x/÷2、4、8，39 抽头半带） | `orx_decim.v`, `tx_interp.v` | 降采样之后、送接口之前的采集点 = `pk_data_r` |
| burst 引擎：同一触发时刻 DDR3 回放 + 采集，`READBACK` 通过 ORx 流引擎发给主机 | `burst_engine.v`, `device.burst_readback()` | 采集到 DDR 与读回的通路已经通了，kc705ctl 已有 `burst readback` |
| ADI TPL DAC 内置 DDS | jesd-bringup `cw` 命令 | 不依赖主机流的 Tx 测试信号源 |
| Talise：`TALISE_getTxSamplePower`（jesd-bringup `txpwr`）、`getTemperature`、PLL 锁定 | `main.c` | 遥测的一部分已经在控制台里验证过 |
| RPC：`TEMPERATURE`、`SET_LO`/`GET_LO`、`JESD_PRBS`、`GET_TX_ATTEN`/`GET_ORX_GAIN` | `rpc.yaml` | 遥测和 LO 的协议入口已有，需要补语义 |

缺口：采集点不能独立于 ORx 流选择（现在采集点就是 ORx 流的源）；Tx 侧插值前（主机速率）没有采集点；不能同时采集两个点；没有 ORx→Tx 环回；没有 FPGA 内的功率统计；FPGA 没有 XADC；遥测没有统一出口；`SET_LO` 还没有定义"射频开着时改频"的完整流程。

## 2. 采集到 DDR3（capture taps）

### 2.1 采集点

dp_core 里所有数据都以 128 bit/拍的形式存在：设备速率下是 2 通道 × 2 样点（SPC=2），主机速率下是打包后的 4 个 sc16。所以采集点就是一个 128 bit 的多路选择，加一个 valid 信号和一个时间戳。

| TAP | 名称 | 信号（全部取已有的寄存器输出） | 速率 | 说明 |
|---|---|---|---|---|
| 0 | `ORX_JESD` | `adc_bus` 打一拍 | 设备速率 | ORx TPL 口原始数据，不经过 `ORX.SRC` |
| 1 | `ORX_SRC` | `orx_bus`（`ORX.SRC` 之后，送降采样前） | 设备速率 | 环回 / 斜坡注入点 |
| 2 | `ORX_HOST` | `pk_data_r`（降采样后，送接口前） | 主机速率 | = 现在 burst 采集的数据 |
| 3 | `TX_JESD` | `dac_bus_q`（插值后，送 TPL 前） | 设备速率 | Tx1/Tx2 由 `TX.CHAN_MASK` 决定 |
| 4 | `TX_HOST` | `dac_src` 在 `up_ready` 时的字（插值前） | 主机速率 | 主机流或 DDR3 回放送进插值器的数据 |
| 5 | `TX_LB_SRC` | 环回源（§3）送进 Tx 选择器前 | 跟环回模式一致 | 检查环回本身 |
| 6 | `RAMP` | 时间斜坡 | 设备速率 | 采集通路自检（掉点、DDR 错误） |

带宽：单点设备速率单通道 491.52 MSPS × 4 B = 1.97 GB/s；双点 3.93 GB/s。KC705 的 DDR3（64 bit，1600 MT/s，峰值 12.8 GB/s）够用。burst 引擎的写入口是每拍 128 bit（245.76 MHz × 16 B = 3.93 GB/s），正好够双点。

### 2.2 双点同时采集

双点模式把 A、B 两个点按现在"两通道"的格式交织：`{B[t+1], A[t+1], B[t], A[t]}`，跟 `iq_pack` 在 `CHAN_MASK=3` 时的格式一致。主机按两通道解交织即可，读回和 sc16 转换都不用改。用途：

* `TX_JESD` + `ORX_JESD`：同一时刻的 Tx 输入和 ORx 输出，可以直接做 DPD 风格的对齐、增益和相位、AM/AM 测量。
* `TX_HOST` + `TX_JESD`、`ORX_JESD` + `ORX_HOST`：插值器或降采样器的输入和输出对比，检查镜像抑制和通带纹波。

限制：两个点的速率必须相同（同为设备速率，或同为主机速率且 LOG2 相同），否则 `DBG.CAP_STATUS.CFG_ERR` 置位、拒绝 ARM。双点时每个点只取一个通道（Tx 侧用 `CAP_CTRL.TX_CH` 选 Tx1 或 Tx2）。

### 2.3 与 burst 引擎的关系

* `DBG.CAP_CTRL.EN=1` 时，burst 引擎的 `s_cap_*` 改接采集点选择器的输出；`EN=0` 时和现在完全一样（`pk_data_r`）。ORx 流引擎不受影响，可以一边正常推流一边采任意点。
* 触发沿用 `BURST.MODE` / `TRIG_TIME` / `IMMEDIATE`，Tx 回放和采集仍然在同一个时间戳对齐，现在的 `align` 测试继续可用。
* 读回仍走 `BURST.CTRL.READBACK` → ORx 流引擎 → PCIe/UDP。读回时的通道掩码和每样点的 tick 数改由 `DBG` 在 ARM 时锁存的值决定（现在用的是 `orx_mask_eff` / `ORX.DECIM`），这样包头的 `chan_mask` 和时间戳步长是对的。
* 时间戳：每个采集点带自己的 `tap_t`（设备速率点 = `time_now` 减去该点到 `time_now` 的固定流水延迟，主机速率点 = 已有的滤波器延迟校正值）。各点的延迟常数在 cocotb 里测出来，写进 RTL 和文档。
* 可选的片上快照缓冲（第 3 阶段）：`SNAP_DEPTH` 参数，默认 0 不生成；设成 8192 时用 16 个 RAMB36（8192 × 128 bit）。不依赖 DDR3 和流引擎，可以用寄存器直接读回（UDP 控制口或 MicroBlaze），在 MIG 或 PCIe 没起来时也能用，并支持电平触发（|I| 或 |Q| 超过门限）和预触发。

### 2.4 kc705ctl：`cap` 与 `fft`

```
kc705ctl cap --tap orx_jesd [--tap-b tx_jesd] -n 65536 [--trig now|<ts>|pps] \
             [--fft 8192] [--window bh|hann|flattop|rect] [--avg welch] \
             [--plot spec,time,iq] [--save cap.npy] [--png cap.png]
kc705ctl fft cap.npy --fft 16384 --window bh --png out.png     # 离线分析已保存的数据
```

* `-n`（样点数）任意设置，向上取整到 64 B；超过 `BURST.DDR_SIZE` 时报错。
* `--fft` 点数任意设置（2 的幂，≤ n）；n > fft 时按 Welch 分段平均（50% 重叠），`--avg none` 只取第一段。
* 窗：rect、hann、blackman-harris（默认）、flattop。按窗的相干增益校正单音的 dBFS，按 ENBW 校正噪底的 dBFS/Hz。
* 输出：dBFS 频谱，自动标出最大单音、SFDR、SNR / SINAD、IQ 镜像（−f）、DC / LO 泄漏、噪底；也能画时域 I/Q 和星座图。`--json` 时只输出这些指标（给 BIST 判定用）。
* 双点时两条频谱画在一张图上，并给出 B/A 的复增益（幅度 dB、相位 °）和整样点延迟（互相关）。
* 依赖：numpy 必需；matplotlib 作为可选依赖 `pip install kc705ctl[plot]`。服务器上无显示时只写 png。
* 数据保存为 `.npy`（complex64，已归一化到满幅 1.0），附 `.json` 元数据（tap、采样率、首样点时间戳、LO、衰减 / 增益、温度），便于以后对比。

第 0 阶段（不改 FPGA）就能做：`--tap orx_jesd|orx_host|tx_jesd` 分别映射为现有的 `ORX.SRC=0, DECIM=0` / `ORX.SRC=0, DECIM=n` / `ORX.SRC=2, DECIM=0`，用的还是现有 burst 采集。代价是采集期间占用 ORx 源选择。

## 3. 环回

### 3.1 FPGA 数字环回模式

| 模式 | 路径 | 用途 | 实现 |
|---|---|---|---|
| A. ORx→Tx JESD（设备速率） | `adc_bus`（ORx 槽 0）→ 增益 → Tx1 和/或 Tx2 的 `dac_bus` | 不经主机的射频直通；测 FPGA 内部固定延迟；外接信号源 → ORx → Tx → 频谱仪，检查两条 JESD 链路和模拟链 | 新的 `DBG.LB_CTRL.TX_SRC=1`，在 `dac_bus_q` 前的选择器多一路 |
| B. 降采样后 → 插值前（主机速率） | `pk_data`（`ORX.DECIM` 输出）→ `tx_interp` 输入 | 采样率变换后、接口前的环回：ORx→÷2^k→×2^k→Tx，检查两组半带滤波器的级联（通带纹波、镜像、混叠）以及时间戳对齐 | `TX_SRC=2`，要求 `TX.INTERP == ORX.DECIM`；替代 `dac_src` 进入 `tx_interp` |
| C. 接口环回（主机速率） | Tx 引擎输出字（`tx_m_tdata`，插值前）→ ORx 打包器（绕过降采样） | 主机 Tx 流原样回到主机 ORx 流：检查 PCIe/UDP、sc12/sc16、时间戳、背压，不需要射频 | `ORX.SRC` 扩为 3 bit，新增 `4 = TX_HOST` |
| D. Tx→ORx（已有） | `dac_bus` → `orx_bus`（`ORX.SRC=2`） | 插值→降采样的整链；`align` 命令 | 不改 |

增益与安全：模式 A、B 带一个 Q1.15 的 `LB_GAIN`，**复位值 0（静音）**，必须显式写入才有输出。Tx 和 ORx 之间如果有射频连接（PA 环回电缆或天线耦合），A、B 会形成闭环。所以：

1. 固件在 RPC `LOOPBACK_ARM` 时检查 Tx 衰减不小于门限（默认 20 dB），不满足就拒绝；
2. `LB_CTRL.ARM` 有看门狗（`LB_TIMEOUT`，按 PPS 秒计数，默认 10 s，0 = 不限），到时自动静音；
3. Tx 跟踪校准只在 ORx enable 为低时运行，环回期间它们会暂停（UG p.113），手册和工具里提示。

可选的 `LB_DELAY`（0–255 拍，SRL 实现）用于人为加延迟，做环路时延或相位测试。各模式的固定延迟（tick）在 cocotb 里测出来，固化为只读寄存器 `LB_LAT`，主机据此对齐。

### 3.2 AD9378 片上测试源（固件，不改 FPGA）

* `TALISE_enableTxNco`：AD9378 内部 Tx NCO 单音，绕过 JESD。和 FPGA DDS 对比，可以把"JESD / FPGA 问题"和"模拟 / 校准问题"分开。
* `TALISE_enableFramerTestData`：ORx framer 发 PRBS 或斜坡，FPGA 端用已有的 PRBS 检查或采集点 0 验证。
* `JESD_PRBS`（RPC 已有）：链路误码。

## 4. 遥测

### 4.1 数字域功率（FPGA）

在 5 个点各放一个功率计：`ORX_JESD`、`ORX_HOST`、`TX1_JESD`、`TX2_JESD`、`TX_HOST`。每个功率计在 2^N 个样点（`PM_LOG2N`，10–24）内统计：

* 平均功率 Σ(I²+Q²)：DSP48E1 平方累加，每个设备速率点 4 个 DSP（2 个样点 × I/Q），带 MREG/PREG 全流水；
* 峰值 max(|I|,|Q|)、削波计数（|x| ≥ `PM_CLIP`，默认 32767）；
* 直流 ΣI、ΣQ（看 LO 泄漏和 DC 偏置）。

统计完成时整组结果锁存一次，通过 `cdc_snapshot` 送到 pkt_clk，并带一个 `SEQ` 计数，主机读到的一组数据保证来自同一个窗口。dBFS 换算在主机或固件里做（满幅正弦 = −3.01 dBFS 的约定写进文档）。

对照：`TALISE_getTxSamplePower` 给出 AD9378 JESD 输入端的 Tx 功率，可以和 `TX*_JESD` 功率计交叉验证；ORx 没有对应的 Talise API（`TALISE_getRxDecPower` 只支持 Rx1/Rx2），所以 ORx 功率以 FPGA 功率计为准。

### 4.2 AD9378（固件，Talise API）

| 量 | API | 备注 |
|---|---|---|
| 芯片温度 | `TALISE_getTemperature` | °C，ARM 内部温度传感器 |
| AuxADC 0–3 | `TALISE_startAuxAdc` / `TALISE_readAuxAdc`（非 pin 模式） | 12 bit 通用电压测量；AD9378-2CE01B 上的连接对照原理图确认 |
| Tx 衰减（DSA 状态） | `TALISE_getTxAttenuation` | Tx1/Tx2，mdB |
| ORx 增益 | `TALISE_getObsRxGain` | 增益索引（如有表则换算成 mdB） |
| PLL 锁定 | `TALISE_getPllsLockStatus` | CLK / RF / AUX |
| LO 频率 | `TALISE_getRfPllFrequency` | RF PLL、AUX PLL |
| Tx JESD 输入功率与 PA 保护 | `TALISE_getTxSamplePower`, `TALISE_getPaProtectErrorFlags` | 需要先 `setPaProtectionCfg`（`txpwr` 已经这样做） |
| 射频状态、跟踪校准 | `getRadioState`, `getEnabledTrackingCals`, `getPendingTrackingCals` | 已在 `calstat` 中 |
| JESD | `readFramerStatus`, `readDeframerStatus` | 已在 `status` 中 |
| AD9528 | SPI 读 PLL1/PLL2 锁定 | 固件已有 SPI |

ORx 内部模拟检波见 §4.2.1。

#### 4.2.1 ORx 内部模拟检波（Yang 2026-12-11 确认：指 AD9378 内部 ORx 通道的模拟检波功率）

查 Talise API 源码（no-OS 2602aeab，`drivers/rf-transceiver/talise/api`）的结论：

* **公开 API 没有任何 ORx 检波 / 功率读回函数。** 模拟峰值检波（APD，TIA 之后）、HB2 数字过载检波以及 `TALISE_getRxDecPower` 都属于 Rx 通道的 AGC（`taliseAgcPeak_t` / `taliseAgcPower_t`，`getAgcPeakRegisters` 只读 `AGC_UNDERRANGE*_0/1`，`getRxDecPower` 只接受 `TAL_RX1/TAL_RX2`）。AD9378-2 没有 Rx 链路，ORx 没有 AGC，这些都用不上。`talise_reg_addr_macros.h` 里与 ORx 相关的寄存器也只有增益索引、DC offset 和配置寄存器，没有检波寄存器。
* **唯一的 API 级出口是 GPIO monitor**（`TALISE_setGpioMonitorOut(monitorIndex, mask)` + `setGpioSourceCtrl` 设为 monitor + `setGpioOe`）。每个 monitor index 把 8 个内部状态信号输出到 GPIO[7:0]（同时复制到 [15:8]，[18:16] 为 out[6:4]）。如果 ORx 的 ADC 过载 / 模拟峰值检波标志在 monitor 表里（UG-1295 的 GPIO monitor 表，本仓库里没有这份文档），就能实时引到 FPGA。19 个 AD9378 GPIO 已经全部接到 FPGA（`fmc_constr.xdc`，`ad9378_gpio_00..18`），硬件上不用改。
* **其次是 SPI 直接读寄存器**：如果 Talise 寄存器表（NDA 文档）里有 ORx 过载 / 峰值检波的状态或粘滞位，固件可以用已有的 `spi_reg_read` 轮询并清除。缺点是只能看到轮询时刻的状态，时间分辨率差。

据此设计三层，从可靠到依赖文档：

1. **数字域（一定可用）**：§4.1 的 `ORX_JESD` 功率计（平均功率、峰值、削波计数）加上 ORx 增益索引，固件按"增益索引 → dB"表把 dBFS 换算成 ORx 输入端的 dBm 估计（`MON.ORX_IN_MDBM`，单点标定：已知功率的信号源接 ORx1/ORx2）。削波计数可以充当 ADC 过载检波。
2. **GPIO monitor 检波计数（FPGA，第 2 阶段，很小）**：`DBG` 新增 8 路 monitor 输入（AD9378 GPIO[7:0] 经两级同步进入 dev_clk）。每路在功率计同一窗口内统计上升沿次数和高电平时间（`GPMON_EDGES[i]`、`GPMON_HIGH[i]`），另有一个粘滞位寄存器（`GPMON_STICKY`，写 1 清）。代价约 8 × 2 个 32 位计数器，约 300 LUT / 600 FF。前提是这些 GPIO 没有被其他功能占用（AuxADC pin 模式、FHM 触发、ARM GPIO 等），固件在配置 monitor 时检查。
3. **寄存器轮询（固件）**：查到寄存器之后，在 `MON` 刷新时读取，结果放进 `MON.ORX_DET`。

确定 monitor index 的办法：先查 UG-1295 的表；如果查不到或者描述不清楚，用新的控制台命令 `gpmon <index> <mask>` 逐个 index 扫描。ORx 接信号源，从低功率扫到过载，看哪个 bit 跟着变（FPGA 计数器直接显示），把结果记进文档和固件表。

注意：Talise SPI 和 ARM 邮箱不能被并发访问。遥测轮询只在没有 RPC job（初始化、校准、重配 LO）运行时做，job 运行时 `MON.VALID` 清零。

### 4.3 FPGA 电压和温度（XADC）

在 MicroBlaze 的 AXI 上加一个 XADC Wizard（AXI4-Lite，100 MHz sys_cpu 时钟，连续序列模式），采 FPGA 温度、VCCINT、VCCAUX、VCCBRAM，以及 KC705 XADC 排针上的 VP/VN 和 VAUX。固件换算后写进 `MON`。选择 AXI IP 而不是在 dp_core 里直接例化 XADC 原语，原因是 DCLK 最高 250 MHz，pkt_clk 正好 250 MHz 卡在上限，而 sys_cpu 100 MHz 时钟域已经有 AXI 互联，代价是一个从端口。调试时也可以直接用 Vivado Hardware Manager 通过 JTAG 读 XADC，不占任何逻辑。

KC705 板上其他电源轨由 UCD9248 管理。按我的理解，它们的 PMBus 只引到排针、没有接到 FPGA 的 I2C 复用器上，需要时用 TI 的 USB 适配器读；这一点要对照 UG810 原理图确认，暂不纳入设计。DDR3 SODIMM 如果带温度传感器，可以通过 PCA9548 第 6 路 I2C 读，列为可选项。

### 4.4 统一出口：`MON` 镜像块

固件每 `MON_PERIOD`（默认 200 ms）把上面所有量写进 FPGA 寄存器块 `MON`（固件所有，和 `SYS.SAMPLE_RATE` 一样的约定）。主机像读普通寄存器一样读，不经过 RPC 邮箱，不会跟正在跑的 job 抢资源，Soapy、kc705ctl、以后的 IIO 桥都能直接用。RPC `TELEMETRY` 提供"立即刷新一次并返回"。

```
kc705ctl mon [--watch 1] [--json] [--log mon.csv]   # 表格；--log 做长时间温漂记录
```

## 5. LO 在线重配

`TALISE_setRfPllFrequency` 要求射频关闭（radioOff）。"在线"的含义是：不重新走 steps 2–8，不断 JESD 链路，流引擎可以继续跑（中间一段数据是无效的），整个过程以毫秒计。

新的 RPC `LO_RETUNE`（job）：

1. 记下当前 Tx / ORx enable 和跟踪校准掩码；`TALISE_radioOff`；
2. `TALISE_setRfPllFrequency(which, f)`，轮询 `getPllsLockStatus` 直到锁定（超时报 `TIMEOUT`）；
3. 按 `flags` 选择：
   * bit0 `RECAL`：用 `CAL_INIT_MASK` 中与频率相关的子集（Tx LOL 内部、Tx QEC、ORx QEC、LB/ORx 相关）跑一次 `runInitCals`，PA 必须关闭；
   * bit1 `AUTO_RECAL`：与上次校准频率差超过 `RECAL_THRESH_HZ`（默认 100 MHz）才校准；
4. 恢复跟踪校准和 enable，`TALISE_radioOn`；
5. 把锁定完成时刻的 `TIME.NOW` 写进 `MON.LO_SETTLED_TS`，主机丢弃这个时刻之前的样点；`MON.RF_LO_HZ` 更新；`JOB_STATUS` 返回耗时（µs）。

`which = AUX_LO` 时只动 ORx 的 AUX PLL（`fdd_2t1r_split` 用例），Tx 不受影响，流程相同。现有的 `SET_LO` 保留为"radio off 时直接设置"，射频开着时返回 `BUSY` 并提示改用 `LO_RETUNE`。Soapy `setFrequency` 调用 `LO_RETUNE`（默认 `AUTO_RECAL`）。

后续可选：Talise 的跳频模式（`TALISE_setFhmConfig` / `setFhmMode` / `setFhmHop`，由 GPIO 触发、在给定范围内快速跳频）。AD9378-2（Tx/ORx 器件）是否支持 FHM、跳频后各个校准怎么处理，都要查 UG 确认，列入第 3 阶段研究。

LO 扫频 BIST（kc705ctl 侧脚本）：在 LO 列表上逐点 `LO_RETUNE` → FPGA DDS 或 Tx NCO 单音 → ORx 采集与功率计 → 记录增益、镜像、LOL 随频率的变化，生成 csv 和图。

## 6. 寄存器与 RPC 增量

### 6.1 `regmap.yaml`

```yaml
  - name: DBG
    base: 0x00009000
    tag: "DB"
    version: 1
    desc: Capture taps, digital loopbacks, power meters; present only if SYS.CAPS.DBG
    regs:
      - {name: BLOCK_ID, offset: 0x00, access: ro, reset: 0x44420001}
      - name: CAP_CTRL
        offset: 0x04
        access: rw
        desc: Burst capture source. Written before BURST.CTRL.ARM; latched at ARM.
        fields:
          - {name: EN,    bits: "0",     desc: "0: capture = ORx pipeline as before; 1: capture = TAP_A (and TAP_B)"}
          - {name: DUAL,  bits: "1",     desc: "Capture TAP_A and TAP_B interleaved as two slots"}
          - {name: TX_CH, bits: "2",     desc: "Tx channel for single-slot Tx taps (0 Tx1, 1 Tx2)"}
          - {name: TAP_A, bits: "11:8",  desc: "0 ORX_JESD 1 ORX_SRC 2 ORX_HOST 3 TX_JESD 4 TX_HOST 5 TX_LB_SRC 6 RAMP"}
          - {name: TAP_B, bits: "15:12"}
      - name: CAP_STATUS
        offset: 0x08
        access: ro
        fields:
          - {name: CFG_ERR,   bits: "0",    desc: "TAP_A / TAP_B rates differ, or tap not built"}
          - {name: RATE_LOG2, bits: "5:4",  desc: "Ticks per captured sample = 2^RATE_LOG2"}
          - {name: CHAN_MASK, bits: "9:8",  desc: "Slot mask used by READBACK"}
      - {name: CAP_LAT, offset: 0x0C, access: ro, desc: "Pipeline delay of TAP_A in ticks (already removed from the timestamp)"}
      - name: LB_CTRL
        offset: 0x10
        access: rw
        fields:
          - {name: TX_SRC, bits: "1:0", desc: "0 normal, 1 ORx JESD -> Tx (device rate), 2 ORx decimated -> Tx interpolator (TX.INTERP must equal ORX.DECIM), 3 zeros"}
          - {name: TX_MAP, bits: "5:4", desc: "bit0 Tx1, bit1 Tx2"}
          - {name: ARM,    bits: "8",   desc: "Loopback output enabled; cleared by LB_TIMEOUT"}
      - {name: LB_GAIN,    offset: 0x14, access: rw, reset: 0, desc: "Q1.15 loopback gain, 0 = mute"}
      - {name: LB_DELAY,   offset: 0x18, access: rw, reset: 0, desc: "Extra delay in dev clocks (0-255)"}
      - {name: LB_TIMEOUT, offset: 0x1C, access: rw, reset: 10, desc: "Seconds (PPS) until ARM clears, 0 = no limit"}
      - {name: LB_LAT,     offset: 0x20, access: ro, desc: "Fixed loop latency of the selected TX_SRC in ticks"}
      - name: PM_CTRL
        offset: 0x40
        access: rw
        fields:
          - {name: LOG2N, bits: "4:0",  reset: 16, desc: "Window = 2^LOG2N samples (10-24)"}
          - {name: RUN,   bits: "8",    desc: "Continuous; results latch at every window end"}
      - {name: PM_CLIP, offset: 0x44, access: rw, reset: 32767, desc: "|I| or |Q| at or above this counts as a clip"}
      # meters m = 0 ORX_JESD, 1 ORX_HOST, 2 TX1_JESD, 3 TX2_JESD, 4 TX_HOST, at 0x100 + 0x20*m
      - {name: PM_PWR_LO, offset: 0x100, stride: 0x20, count: 5, access: ro, desc: "sum(I^2+Q^2) >> LOG2N, LO latches HI and the set"}
      - {name: PM_PWR_HI, offset: 0x104, stride: 0x20, count: 5, access: ro}
      - {name: PM_PEAK,   offset: 0x108, stride: 0x20, count: 5, access: ro, desc: "max(|I|,|Q|) in the window"}
      - {name: PM_CLIPS,  offset: 0x10C, stride: 0x20, count: 5, access: ro}
      - {name: PM_DC_I,   offset: 0x110, stride: 0x20, count: 5, access: ro, desc: "mean I (signed)"}
      - {name: PM_DC_Q,   offset: 0x114, stride: 0x20, count: 5, access: ro}
      - {name: PM_SEQ,    offset: 0x118, stride: 0x20, count: 5, access: ro, desc: "Window counter"}
      # AD9378 GPIO monitor inputs (ORx detector flags), same window as the power meters
      - {name: GPMON_EDGES,  offset: 0x200, count: 8, access: ro, desc: "Rising edges of AD9378 GPIO[i] in the last window"}
      - {name: GPMON_HIGH,   offset: 0x220, count: 8, access: ro, desc: "dev clocks GPIO[i] was high in the last window"}
      - {name: GPMON_STICKY, offset: 0x240, access: rc, desc: "bit i: GPIO[i] was high since last clear"}
      - {name: GPMON_LEVEL,  offset: 0x244, access: ro, desc: "Current synchronised GPIO[7:0]"}

  - name: MON
    base: 0x0000A000
    tag: "MN"
    version: 1
    desc: Telemetry mirror, written by kc705-cfgd every MON_PERIOD; hosts read only
    regs:
      - {name: BLOCK_ID,        offset: 0x00, access: ro, reset: 0x4D4E0001}
      - {name: SEQ,             offset: 0x04, access: rw, owner: fw, desc: "Incremented after each complete update"}
      - {name: VALID,           offset: 0x08, access: rw, owner: fw, desc: "bit per group: 0 XADC 1 AD temp 2 AuxADC 3 gain/atten 4 PLL/LO 5 Tx power 6 JESD"}
      - {name: PERIOD_MS,       offset: 0x0C, access: rw, owner: fw}
      - {name: FPGA_TEMP_MC,    offset: 0x10, access: rw, owner: fw, desc: "signed m°C"}
      - {name: FPGA_TEMP_MAX_MC, offset: 0x14, access: rw, owner: fw}
      - {name: VCCINT_MV,       offset: 0x18, access: rw, owner: fw}
      - {name: VCCAUX_MV,       offset: 0x1C, access: rw, owner: fw}
      - {name: VCCBRAM_MV,      offset: 0x20, access: rw, owner: fw}
      - {name: XADC_VP_MV,      offset: 0x24, access: rw, owner: fw}
      - {name: XADC_VAUX_MV,    offset: 0x28, access: rw, owner: fw, count: 2, desc: "VAUX0, VAUX8 (KC705 XADC header)"}
      - {name: AD_TEMP_MC,      offset: 0x40, access: rw, owner: fw}
      - {name: AD_AUXADC,       offset: 0x44, access: rw, owner: fw, count: 4, desc: "[15:0] mV, [31:16] raw code"}
      - {name: ORX_IN_MDBM,     offset: 0x54, access: rw, owner: fw, desc: "ORx input power estimate: ORX_JESD meter dBFS + gain table + calibration, signed mdBm"}
      - {name: ORX_DET,         offset: 0x58, access: rw, owner: fw, desc: "ORx analog detector flags from SPI polling (layout set once the registers are known)"}
      - {name: TX_ATTEN_MDB,    offset: 0x60, access: rw, owner: fw, count: 2}
      - {name: ORX_GAIN,        offset: 0x68, access: rw, owner: fw, desc: "[7:0] index [8] input (0 ORx1, 1 ORx2) [31:16] gain mdB"}
      - {name: PLL_LOCK,        offset: 0x6C, access: rw, owner: fw, desc: "bit0 CLK 1 RF 2 AUX 4 AD9528 PLL1 5 AD9528 PLL2"}
      - {name: RF_LO_HZ_LO,     offset: 0x70, access: rw, owner: fw}
      - {name: RF_LO_HZ_HI,     offset: 0x74, access: rw, owner: fw}
      - {name: AUX_LO_HZ_LO,    offset: 0x78, access: rw, owner: fw}
      - {name: AUX_LO_HZ_HI,    offset: 0x7C, access: rw, owner: fw}
      - {name: LO_SETTLED_TS_LO, offset: 0x80, access: rw, owner: fw, desc: "TIME.NOW when the last LO_RETUNE re-locked"}
      - {name: LO_SETTLED_TS_HI, offset: 0x84, access: rw, owner: fw}
      - {name: TX_PWR,          offset: 0x88, access: rw, owner: fw, count: 2, desc: "TALISE_getTxSamplePower raw (32768 = 0 dBFS)"}
      - {name: PA_PROT_FLAGS,   offset: 0x90, access: rw, owner: fw}
      - {name: RADIO_STATE,     offset: 0x94, access: rw, owner: fw, desc: "TALISE_getRadioState"}
      - {name: TRACK_CALS,      offset: 0x98, access: rw, owner: fw, desc: "[15:0] enabled [31:16] pending"}
      - {name: JESD,            offset: 0x9C, access: rw, owner: fw, desc: "[7:0] framer [15:8] deframer [23:16] FPGA rx/tx state"}
```

另外：`SYS.CAPS` 新增 `DBG`（bit 7）和 `XADC`（bit 16）；`ORX.SRC.SEL` 扩为 `2:0`（ORX 块版本升为 2，新增 `4 = TX_HOST` 接口环回）。

### 6.2 `rpc.yaml`（新增 0x008x 调试 / 遥测段，`LO_RETUNE` 放在频率段）

```yaml
  - {name: LO_RETUNE,       code: 0x0023, args: [which, freq_hz:u64, flags], job: true, desc: "Radio-on retune: radioOff, set PLL, wait lock, optional recal (flags bit0 RECAL, bit1 AUTO_RECAL), radioOn. JOB_STATUS err_code = elapsed us on success"}
  - {name: TELEMETRY,       code: 0x0080, desc: "Refresh MON now and return its words", reply: [seq, valid, "words:u32[38]"]}
  - {name: MON_CFG,         code: 0x0081, args: [period_ms, group_mask]}
  - {name: AUXADC_READ,     code: 0x0082, args: [channel, samples], reply: [code, mv]}
  - {name: ORX_DET_CFG,     code: 0x0083, args: [monitor_index, monitor_mask, gpio_base], desc: "Route Talise GPIO monitor signals (ORx detector flags) to GPIO[7:0] for DBG.GPMON; 0xFF = off. Refused if those GPIOs are in use"}
  - {name: ORX_PWR_CAL,     code: 0x0089, args: [input, gain_index, ref_mdbm], desc: "One-point calibration of MON.ORX_IN_MDBM with a known input power"}
  - {name: TX_SAMPLE_POWER, code: 0x0084, args: [chan, avg_duration], reply: [raw, mdbfs]}
  - {name: TX_NCO,          code: 0x0085, args: [enable, tx1_khz, tx2_khz], desc: "TALISE_enableTxNco test tone (bypasses JESD)"}
  - {name: FRAMER_TEST,     code: 0x0086, args: [pattern, enable], desc: "TALISE_enableFramerTestData on the ORx framer"}
  - {name: LOOPBACK_ARM,    code: 0x0087, args: [tx_src, tx_map, gain_q15, timeout_s], desc: "Checks Tx attenuation >= LB_MIN_ATTEN, keeps ORx enabled, then sets DBG.LB_*"}
  - {name: LOOPBACK_STOP,   code: 0x0088}
```

`kc705_radio_ops_t` 相应增加 `telemetry()`、`aux_adc()`、`tx_nco()`、`framer_test()`、`lo_retune()`。`radio_sim.c` 给出模型值（例如温度随时间缓慢变化、LO 重配 2 ms 完成），kc705-sim 和 pytest 不接硬件也能覆盖这些功能。

## 7. FPGA 资源与时序

当前（routed，util_hier.rpt）：84.2k LUT（41%）、110.9k FF（27%）、212 RAMB36（48%）、402 DSP（48%），XC7K325T。

| 增量 | LUT | FF | DSP | RAMB36 | 时钟域 |
|---|---|---|---|---|---|
| 采集点多路选择 + 打拍 + 时间戳（7 路 × 128 bit） | ~700 | ~900 | 0 | 0 | dev |
| 双点交织 + 读回掩码 | ~250 | ~300 | 0 | 0 | dev |
| 环回源选择、增益（4 个 25×18 乘法）、LB_DELAY SRL | ~500 | ~400 | 4 | 0 | dev |
| 接口环回（ORX.SRC=4） | ~150 | ~130 | 0 | 0 | dev |
| 功率计 × 5（平方累加、峰值、削波、DC） | ~800 | ~1500 | 16–20 | 0 | dev |
| GPIO monitor 计数 × 8（ORx 检波标志） | ~300 | ~600 | 0 | 0 | dev |
| DBG / MON 寄存器、CDC | ~1000 | ~1000 | 0 | 0 | pkt |
| XADC Wizard（AXI） | ~400 | ~400 | 0 | 0 | sys_cpu |
| **合计** | **~4.1k（+2.0%）** | **~5.2k（+1.3%）** | **~24（+2.9%）** | **0** | |
| 可选快照缓冲 8192 × 128 bit | ~300 | ~400 | 0 | 16 | dev |

时序（dev_clk 245.76 MHz，现在余量很小）的规则：

1. **只从已有的寄存器输出取数**（`adc_bus` 打拍、`orx_bus`、`pk_data_r`、`dac_bus_q`），不从组合网络取，所以不会给现有路径增加扇出深度。每个采集点进入选择器前先打一拍，选择器输出再打一拍。
2. **配置单独走一组 CDC**：`DBG` 的配置不并进 `u_cfg_dev`（那组的扇出曾是 r2 的最差路径起点），自己用 `cdc_bits` 加一级 `max_fanout` 复制寄存器。选择码在 dev 域先译码成 one-hot 再寄存。
3. **唯一进入现有关键路径的改动**是 Tx 源选择：`dac_bus_q` 前的 2 选 1 变成 4 选 1，仍然是一级 LUT6。环回数据在进入选择器前已经打拍并乘好增益（DSP 全流水，AREG/BREG/MREG/PREG）。
4. 功率计的 DSP 使用级联累加（PCIN/PCOUT），关闭 DSP 输出到 fabric 的组合路径；结果每窗口只锁存一次，用 `cdc_snapshot` 过到 pkt。
5. 参数 `DBG_EN`（默认 1）和 `SNAP_DEPTH`（默认 0）。第一次实现时先编一版 `DBG_EN=0` 和一版 `DBG_EN=1` 对比 WNS 和利用率；如果 dev_clk 余量变负，用 `timing_by_module.tcl` 定位，必要时给 DBG 加 pblock，或把功率计挪到采集点选择之后只保留 2 个。
6. 多线程构建沿用 MSI 构建机设置（26 线程）。

## 8. 固件工作

| 项 | jesd-bringup 控制台（现在上板用的） | kc705-cfgd（最终） |
|---|---|---|
| 遥测 | `mon` 命令：一次打印全部量；`mon <ms>` 周期刷新 `MON` 块 | `telemetry()` + 主循环里的周期刷新（和 FW_HEARTBEAT 同一处） |
| XADC | 驱动 XADC Wizard 寄存器（无需 BSP 驱动，直接读 0x200+ 状态寄存器） | 同左 |
| AuxADC | `auxadc <ch>` | `AUXADC_READ` |
| ORx 模拟检波 | `gpmon <index> <mask>`（配置 monitor 并打印 FPGA 计数）、`orxpwr`（dBFS + 增益 → dBm） | `ORX_DET_CFG`、`ORX_PWR_CAL`，结果进 `MON` |
| LO 在线重配 | 把现有 `lo <MHz>`（只对下次 init 生效）改成射频开着时直接走 §5 流程；`lo <MHz> recal` | `LO_RETUNE` job |
| Tx NCO / framer 测试 | `nco <kHz>`、`ftest <pattern>` | `TX_NCO`、`FRAMER_TEST` |
| 采集与环回 | `cap` 增加 tap 参数；`lb <mode> <gain>` | `LOOPBACK_ARM/STOP`；采集由主机直接写寄存器 |
| BIST 汇总 | `bist`：斜坡采集、DDS→Tx JESD→ORx 数字环回比对、PRBS、温度和电压范围，打印 PASS/FAIL | `kc705ctl bist`（主机侧编排，固件只提供原语） |

## 9. 分阶段计划

| 阶段 | 内容 | 是否需要重编 | 可以在哪次 debug 测 |
|---|---|---|---|
| **P0** | kc705ctl `cap`/`fft`/`mon`（用现有 ORX.SRC + DECIM + burst）；用 `r` 命令和 GPIO monitor 摸清 ORx 检波信号（FPGA 现有 axi_gpio 就能读 GPIO 电平）；固件 `mon`（AD9378 温度、衰减、增益、PLL、Tx 功率、AuxADC）、`lo` 在线重配、`nco`、`ftest`；kc705-sim 模型 | 只编固件 | 下一次上板 |
| **P1** | FPGA `DBG`：采集点、双点采集、环回模式 A/B/C、`LB_GAIN` 安全机制；`MON` 寄存器块；`CAPS.DBG`；cocotb 测试；regmap/rpc 生成文件 | FPGA + 固件 | P0 之后 |
| **P2** | 功率计 × 5；GPIO monitor 计数（ORx 检波）；XADC Wizard；`TELEMETRY`/`MON_CFG` RPC 和 kc705-cfgd 实现；`kc705ctl bist` | FPGA + 固件 | P1 之后 |
| **P3（可选）** | 片上快照缓冲 + 电平触发；LO 扫频 BIST；FHM 跳频研究；DDR3 SODIMM 温度 | 视情况 | 按需 |

每个阶段都是一个独立的 PR，带仿真测试；上板结果写进 `docs/` 并更新本文。

## 10. 测试计划

### 10.1 仿真（不接硬件）

* cocotb（`fpga/tb`）：`test_dbg_taps.py`：每个采集点注入已知序列，检查 DDR3 写入的数据与时间戳（含 `CAP_LAT`）；双点交织格式；`CFG_ERR`。`test_dbg_loopback.py`：模式 A/B/C 比特精确、`LB_LAT` 常数、`LB_GAIN=0` 静音、`LB_TIMEOUT`。`test_pm.py`：功率计与 numpy 计算一致（整数精确），峰值、削波、DC。
* 回归：现有 `test_dp_core.py`、`test_burst_engine.py`、`test_resample.py` 在 `CAP_CTRL.EN=0` 下结果不变。
* 主机：pytest 跑 kc705ctl `cap`/`fft`/`mon`/`lb`/`lo` 对 kc705-sim；FFT 指标用合成信号验证（已知单音 → dBFS 误差 < 0.05 dB，已知镜像 → IRR 误差 < 0.5 dB）。

### 10.2 上板

| # | 测试 | 方法 | 通过标准 |
|---|---|---|---|
| H1 | 采集通路自检 | `RAMP` 点，采 16M 样点 | 斜坡连续无跳变，`BURST.ERR_COUNT=0` |
| H2 | Tx JESD 口 | FPGA DDS 单音 → `TX_JESD` 采集 + FFT；对照 `txpwr` | 频率、幅度与 DDS 设置一致；功率计 vs Talise 功率差 < 0.2 dB |
| H3 | 接口环回 | 主机 Tx 流（伪随机）→ `ORX.SRC=4` → 主机 ORx 流 | 比特精确，时间戳偏差 0，PCIe x4 与 SFP 各跑一遍 |
| H4 | 插值 / 降采样 | 主机多音 → 双点 `TX_HOST`+`TX_JESD`；`ORX_JESD`+`ORX_HOST` | 镜像抑制 > 70 dB，混叠抑制 > 69 dB，通带纹波符合设计 |
| H5 | 射频链路 | Tx1 → 衰减器 → ORx1；DDS 与 Tx NCO 两种激励 | ORx 频谱中单音、镜像、LOL 与 calibration.md 结果一致；两种激励的差异 < 0.5 dB |
| H6 | ORx→Tx 环回（模式 A） | 信号源 → ORx1，Tx1 → 频谱仪（无 Tx→ORx 连接） | 输出 = 输入 × 增益；`LB_LAT` 用脉冲测量一致；`LB_GAIN=0` 时输出静音；看门狗到时静音 |
| H7 | 降采样后环回（模式 B） | 同 H6，`DECIM=INTERP=1/2/3` | 通带内平坦，镜像符合 H4 |
| H8 | 功率计 | 与 H2/H5 采集数据离线计算对比 | 差异 < 0.05 dB；削波计数在满幅时正确 |
| H8b | ORx 模拟检波 | 信号源 → ORx1/ORx2，从 −40 dBFS 扫到过载；`gpmon` 扫 monitor index | 找到过载 / 峰值检波标志所在的 index 和 bit；`GPMON_EDGES` 在过载点附近开始计数；`ORX_IN_MDBM` 与信号源误差 < 1 dB（单点标定后，同一增益索引） |
| H9 | 遥测 | `kc705ctl mon --watch 1 --log`，跑 30 min 推流 | VCCINT 1.00 V ±3%、VCCAUX 1.80 V ±3%、VCCBRAM 1.00 V ±3%；FPGA 与 AD9378 温度合理且平滑上升；`SEQ` 持续递增；推流无丢包 |
| H10 | LO 在线重配 | 2.40 → 2.45 → 3.50 GHz，单音 + ORx 采集 | PLL 锁定，`LO_RETUNE` 耗时记录（目标 < 10 ms 不含校准）；`AUTO_RECAL` 后 LOL / 镜像回到初次校准水平；`LO_SETTLED_TS` 之后数据有效 |
| H11 | 回归 | 完整比特流时序 | 所有时钟 WNS ≥ 0；利用率增量与 §7 估计相差 < 30% |

## 11. 待确认

1. ORx 模拟检波：UG-1295 GPIO monitor 表里哪个 index 带 ORx 过载 / 峰值检波标志；Talise 寄存器表里是否有可读的 ORx 检波状态寄存器（两者都要查 NDA 文档或上板扫描，§4.2.1）。AuxADC 0–3 在 AD9378-2CE01B 上的连接。
2. AD9378-2 是否支持 FHM 跳频模式（UG）。
3. `LO_RETUNE` 的重新校准子集：Tx QEC / Tx LOL 内部校准在频率变化后是否必须重跑，还是靠跟踪校准收敛即可（需要上板对比 H10）。
4. 环回模式 A 的安全门限默认值（Tx 衰减 ≥ 20 dB）是否合适。
5. KC705 的 UCD9248 PMBus 是否能从 FPGA 访问（UG810）；能访问的话，板级电源轨也可以加进 `MON`。
