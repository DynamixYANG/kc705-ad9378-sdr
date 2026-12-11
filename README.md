# kc705-ad9378-sdr

KC705 (XC7K325T) + AD9378-2 宽带发射/观测接收 SDR：FPGA 镜像、MicroBlaze 固件、主机库、SoapySDR 驱动和命令行配置工具。

*KC705 + AD9378-2 (Talise, 2 Tx + 1 ORx, no Rx) wideband SDR: FPGA image, MicroBlaze firmware, host library (libkc705), SoapySDR driver and the `kc705ctl` config tool. Status first, then design.*

---

## 0. 当前状态（2026-12-11）

**一句话：** 时钟、两条 JESD204B 链路（Tx 4 lane / ORx 2 lane，9.8304 Gb/s）、PCIe Gen2 x4 XDMA 双向流、ORx 实时瀑布图都已在硬件上跑通；能跑真板子的是 `jesd-bringup` 固件（UART 控制台）。SoapySDR / gqrx / kc705ctl 目前只能接仿真后端，因为 `kc705-cfgd` 还没有 Talise 后端。

### 0.1 代码在哪个分支

| 分支 / PR | 内容 | 与 main 的关系 |
|---|---|---|
| `main`（默认分支） | 早期整体方案：寄存器表、主机库、Soapy、仿真、FPGA 工程初版 | **落后**：最新代码都在 PR 2，还没合并 |
| [PR 2](https://github.com/DynamixYANG/kc705-ad9378-sdr/pull/2) `claude/project-thread-asns9c`（头 `334430c`） | **当前主线**：AD9378-2 适配、use case、主机链路限速与 FPGA 半带变速、JESD 建链固件、时序收敛、ORx 512 KB FIFO、PCIe 收发线程、前面板 LED/LCD、Tx 256 KB FIFO、Tx 建链重试 | 比 main 多 30 个提交 |
| [PR 1](https://github.com/DynamixYANG/kc705-ad9378-sdr/pull/1) `claude/project-thread-y100tg` | 独立的上板检测工程 `fpga/bringup/`（Si5324、SPI、LCD 等板级自检） | 基于旧 main，**未并入 PR 2**；合并前需要 rebase |
| [PR 3](https://github.com/DynamixYANG/kc705-ad9378-sdr/pull/3)（草稿）`claude/project-thread-uduh7v` | BIST / 调试功能设计文档 | 基于 PR 2 的旧头（`69c56e3`），落后 PR 2 九个提交 |
| 本 README 所在分支 `claude/project-thread-v98056` | 本文档 + `docs/handover/` | 基于 PR 2 头 `334430c` |

建议合并顺序：PR 2 → main，然后 rebase PR 3（只有文档）和 PR 1。

### 0.2 已实现并在硬件上验证

| 项目 | 结果 |
|---|---|
| AD9528 时钟 | 122.88 MHz VCXO 自由运行，PLL2 → 245.76 MHz 器件/FPGA 参考，SYSREF 960 kHz |
| JESD204B Tx（deframer A，L=4 M=4 F=2 K=32） | DATA 状态，SYNC~ 高，deframer 状态 0x86 |
| JESD204B ORx（framer B，L=2 M=2 F=2 K=32） | DATA 状态；ORx 实测单音、无单音频谱见项目文件 `orx_cw10M_att30.png` |
| PRBS31 | 所有 lane 0 错误 |
| 数字 Tx→ORx 时间戳对齐（`align`） | 通过 burst 引擎逐样点对齐（round 4/5/6 `r*_align.txt`） |
| 时序 | dp_core 时序在 round 6 收敛；`2829c98` 镜像在板上运行 |
| PCIe XDMA Gen2 x4，BPI flash 启动 | KC705 上电从 BPI flash 加载（SW13 = 0 0 0 1 0），再开主机，链路稳定在 Gen2 x4 |
| C2H（ORx → 主机） | ORX.DECIM /8 245.9 MB/s、/4 491.8 MB/s、/2 983.5 MB/s 无丢包（512 KB FIFO，/2 时 HWM 91%）；/1 需要 1966 MB/s，实测 1.36–1.63 GB/s，受链路限制 |
| H2C（主机 → Tx） | TX.INTERP x8 / x4 / x2 在 16 个 AIO 并发下无欠载；x1 受链路限制 |
| ORx 实时瀑布图 | `tools/orx-viewer/run_orx_waterfall.sh <LO_MHz>`（C 接收 + Python 画图，GUI 下约 1–2 次丢包/秒；分支 `claude/orx-waterfall-viewer`） |
| Tx→ORx 校准 | 只用初始化校准：ORx 放到 AUX LO 把镜像分开后，Tx 镜像 -54.7 dBc（64 KB）/ -61.1 dBc（1 MB 采集），指标 65 dB；Tx LOL 约 -55…-65 dBFS（接近 ORx 噪底，不可靠，指标 -82 dBFS）；**ORx 镜像只有 -25 dBc**（ORx1 QEC 停在 0%）；跟踪校准不收敛，暂停。详见分支 `claude/tx-cal-spec` 的 `TX_CAL_NOTES.md` |
| 主机软件 | libkc705 / SoapyKC705 / kc705ctl 对仿真器 ctest 67/67 通过；PCIe 传输层（收线程、AIO 发送）已在真板上测速 |

### 0.3 已实现、只在仿真或未完整验证

| 项目 | 状态 |
|---|---|
| Tx JESD 初始化竞争的修复（固件按固定顺序建链，最多重试 5 次，`5bd9694`） | 已提交，**待上板验证** |
| 新镜像 `334430c`（前面板 LED/LCD、Tx FIFO 256 KB、时序修复） | 正在 MSI 构建服务器上编译，板上仍是 `2829c98` |
| SFP+ 10GbE UDP 传输 | RTL + cocotb 仿真通过，未上板 |
| DDR3 突发播放/采集 + 回读 | 仿真通过；`align` 已在板上用到采集通路 |
| FPGA 半带插值/抽取 /2 /4 /8 | 仿真通过，板上测速时用到 |
| TDD、PPS、定时发送 | 仿真通过，未上板 |
| use case 预设、链路限速、Soapy 设置项 | 仿真器上通过（`kc705-cfgd` sim 后端） |

### 0.4 待实现

| 项目 | 说明 |
|---|---|
| `kc705-cfgd` Talise 后端（`radio_talise.c`） | **最优先**：有了它 Soapy / gqrx / kc705ctl 才能控制真板。现在真板只能用 `jesd-bringup` |
| BIST / 调试功能 | 设计见 [docs/handover/bist-debug-plan.md](docs/handover/bist-debug-plan.md)（P0 只改固件 + kc705ctl，P1 起加 FPGA DBG 块） |
| 491.52 MSPS 全速率连续流 | Gen2 x4 不够（需要 1966 MB/s）。两个方案未定：12 bit 打包（sc12，1.47 GB/s，余量很小）或 368.64 MSPS 重采样 |
| DDR3 环形缓冲 | 放在 C2H FIFO 前，提供秒级缓冲；已推迟 |
| Tx 校准 | 跟踪校准需要 ORx 门控窗口；暂停 |
| `lo` 命令支持小数 MHz | 现在只接受整数 MHz |
| IIO Oscilloscope 接入 | 方案存档，暂不实施：[docs/handover/iio-oscilloscope-plan.md](docs/handover/iio-oscilloscope-plan.md) |
| gqrx | 需要 Talise 后端；i7-6700 也跑不动 245.76 MSPS |
| Vivado 许可证 | 60 天 Enterprise 评估许可（在 MSI 上）**2027-02-09 到期**；之前要么换 Vivado 2026.x 免费版（支持 XC7K325T，需要移植 ADI HDL），要么拿到 KC705 替换 voucher |

### 0.5 台架机上的工作（2026-12-11 已推送为独立分支，未开 PR、未合并）

| 分支 | 基于 | 内容 | 与 PR 2 的关系 |
|---|---|---|---|
| [`claude/orx-buffering-7`](https://github.com/DynamixYANG/kc705-ad9378-sdr/tree/claude/orx-buffering-7) | `69c56e3` | 5 个提交：前 4 个与 PR 2 的 `5660eee`…`0ba8e4a` 内容一致；`bdd70b6` 是台架脚本 `firmware/jesd-bringup/run/`（JTAG 加载、XDMA 加载、PCIe C2H/H2C 测速、Tx PRBS、频谱/对齐测量） | 只有台架脚本是新的。脚本写死台架机路径 `/home/yang/...`；`tx_rt_sudo.sh` 把 XDMA 完成线程设成实时优先级，已知有害（见 `docs/host.md`），不要再用 |
| [`claude/orx-waterfall-viewer`](https://github.com/DynamixYANG/kc705-ad9378-sdr/tree/claude/orx-waterfall-viewer) | `1ef9b17` | `tools/orx-viewer/`：C 全速率 drain + Python 频谱/瀑布图，`run_orx_waterfall.sh <LO_MHz>`，`xdma_persist.sh` | 可直接 rebase 到 PR 2 头 |
| [`claude/tx-cal-spec`](https://github.com/DynamixYANG/kc705-ad9378-sdr/tree/claude/tx-cal-spec) | `69c56e3` | ORx 切到 AUX LO 分离 Tx/ORx 镜像、1 MB 采集、扫频脚本、`firmware/jesd-bringup/scripts/cal/TX_CAL_NOTES.md`（指标、方法、结果） | 改了 `jesd-bringup/src/main.c`，合并到 PR 2 头时需要和 Tx 建链重试（`5bd9694`）一起检查冲突 |

目前没有已知只存在于台架机上的代码。

---

## 1. 设计目标与关键指标

**目标：** 用一块 KC705 和 AD9378-2 评估卡做 2 发 1 观测的宽带发射机平台，主要面向 DPD / 发射机线性化和宽带信号回放：两路 Tx 由主机实时流或 DDR3 回放驱动，ORx 观测 PA 输出，Tx 与 ORx 在同一时间基准上逐样点对齐。

| 指标 | 数值 |
|---|---|
| 通道 | Tx1、Tx2；ORx 一路（ORX1/ORX2 二选一，同一时刻只有一路工作） |
| 采样率（JESD 侧） | 491.52 MSPS（`tx491_orx491`）或 245.76 MSPS（`tx245_orx245`）；122.88 / 307.2 MSPS 不满足 lane 速率限制 |
| 带宽 | Tx 400 MHz；ORx 450 MHz（491.52 档）/ 200 MHz（245.76 档） |
| 样点格式 | 16 bit I + 16 bit Q（sc16，4 B/样点）；可选 sc12 |
| JESD204B lane 速率 | 20 × IQ 速率：491.52 MSPS 时 9.8304 Gb/s；器件时钟 245.76 MHz，2 样点/时钟 |
| 主机接口 | PCIe XDMA（FPGA 按 Gen2 x8 生成，M910x 插槽实际 Gen2 x4）；SFP+ 10GbE UDP（未上板） |
| 主机速率变换 | FPGA 内 39 抽头半带级联，÷/× 1、2、4、8；通带 0–0.4×输出速率纹波 0.006 dB，阻带 ≥0.6× 处 -68 dB |
| 缓冲 | ORx 载荷 FIFO 512 KB，PCIe C2H FIFO 64 KB，Tx FIFO 256 KB，DDR3 突发区 960 MB |
| 包格式 | 32 B 包头 + 最多 65504 B 载荷 = 64 KB（一个 C2H 描述符） |
| 时间戳 | 64 bit，器件速率 tick；Tx 定时发送，ORx 每包首样点时间戳，PPS 对齐 |

连续流需求（sc16）：

| 场景 | 字节率 | Gen2 x4 实测 |
|---|---|---|
| ORx 1 路 491.52 MSPS | 1966 MB/s | 不够（1.36–1.63 GB/s） |
| ORx 491.52 /2 = 245.76 MSPS | 983 MB/s | 无丢包 |
| Tx 2 路 491.52 MSPS | 3932 MB/s | 不够，用 DDR3 回放或插值 |
| Tx 1 路 491.52 /2 | 983 MB/s | 无欠载 |

---

## 2. 硬件平台

| 设备 | 说明 |
|---|---|
| **Xilinx KC705**（Rev C+） | XC7K325T-2FFG900C；DDR3 SODIMM 1 GB（64 bit，1600 MT/s）；PCIe x8 金手指；SFP+；BPI flash；16x2 LCD、8 LED、拨码/按键 |
| **AD9378-2 评估卡 AD9378-2CE01B** | 接 KC705 **FMC HPC**；Talise 系列（与 ADRV9008-2 / ADRV9009 同一 API）；2 Tx + ORx1/ORX2，无 Rx；外接 5–12 V 电源（P501），VADJ 2.5 V |
| **AD9528**（卡上） | JESD 时钟芯片：OUT1 → FPGA GBTCLK1（245.76 MHz），OUT3 → FPGA SYSREF，OUT12/13 → AD9378 |
| **Si5324**（KC705 上） | SFP 参考时钟，固件经 I2C 配置为 156.25 MHz |
| **主机 Lenovo ThinkCentre M910x** | i7-6700，Ubuntu 22.04，KC705 插 PCIe 槽（链路 Gen2 x4）；XDMA 驱动开机自动加载（`poll_mode`）；JTAG / UART 也接在这台 |
| **构建服务器 MSI** | i7-14700K（28 线程，Vivado 用 26），WSL2 Ubuntu 22.04，Vivado 2023.2 + 评估许可 |

FPGA 的寄存器窗口、DDR3 分区、中断、GPIO、SPI 片选、LED 含义见 [fpga/README.md](fpga/README.md)。

---

## 3. 系统架构

```
              ┌──────────── 主机 (ThinkCentre M910x, Ubuntu 22.04) ─────────────┐
              │  gqrx / GNU Radio / 应用                                         │
              │        │ SoapySDR API                                            │
              │  SoapyKC705 (driver=kc705)      kc705ctl (Python CLI)            │
              │        └──────────┬──────────────────┘                           │
              │              libkc705：传输层 (PCIe / UDP / mock)、包编解码、     │
              │              样点转换、RPC 客户端、burst 管理                     │
              │        /dev/xdma0_c2h_0, _h2c_0, _user         UDP 49705/49706   │
              └─────────────────┬──────────────────────────────────┬─────────────┘
                     PCIe Gen2 x4 (XDMA)                     SFP+ 10GbE
              ┌─────────────────┴──────────────────────────────────┴─────────────┐
              │ KC705 FPGA：kc705_dp_core（数据通路）+ ADI JESD204B + MIG DDR3      │
              │   + MicroBlaze（jesd-bringup / kc705-cfgd 固件）+ 前面板           │
              └─────────────────┬────────────────────────────────────────────────┘
                     FMC HPC：JESD204B 6 lane + SPI + GPIO + SYSREF
              ┌─────────────────┴────────────────────────────────────────────────┐
              │ AD9378-2CE01B：AD9378-2（Talise）+ AD9528                          │
              └──────────────────────────────────────────────────────────────────┘
```

软件分层：

* **控制面**：主机 → (PCIe BAR0 / UDP 控制口) → 128 KB 寄存器窗口 → 邮箱 RPC → MicroBlaze 固件 → Talise API → SPI → AD9378。寄存器表和 RPC 唯一来源是 `docs/regmap/regmap.yaml` / `rpc.yaml`，生成主机、固件、FPGA 三方的头文件。
* **数据面**：FPGA 内全部由 `kc705_dp_core` 处理：Tx 流 / DDR3 回放 → 插值 → JESD Tx；JESD ORx → 源选择 → 抽取 → 打包 → PCIe/UDP；DDR3 突发采集。
* **固件**：`firmware/jesd-bringup`（现在真板上用的，UART 控制台 + LCD）；`firmware/kc705-cfgd`（RPC 服务器，最终固件，目前只有 sim 后端）。

---

## 4. 完整系统框图（速率、采样率、时钟域、采集点）

```mermaid
flowchart LR
  subgraph HOST["主机 M910x"]
    APP["Soapy / kc705ctl / orx-viewer"]
    LIB["libkc705<br/>RX 线程 32×64 KB<br/>TX AIO 16 并发"]
    APP --- LIB
  end

  subgraph FPGA["KC705 XC7K325T"]
    direction LR
    subgraph PCIE["PCIe 域 userclk2 250 MHz (userclk1 500)"]
      XDMA["XDMA Gen2 x8 IP<br/>(链路 Gen2 x4)<br/>C2H / H2C / BAR0"]
    end
    subgraph ETH["10GbE 域 156.25 MHz<br/>(SFP TX/RXOUTCLK 322.27)"]
      UDP["UDP 传输层<br/>verilog-ethernet"]
    end
    subgraph PKT["pkt_clk 250 MHz (CDC 枢纽)"]
      MUX["transport_mux"]
      C2HF["C2H FIFO 64 KB"]
      PKTZ["orx_packetizer<br/>32 B 头 + 65504 B"]
      TXE["tx_engine<br/>Tx FIFO 256 KB<br/>定时发送"]
      REGS["寄存器 128 KB 窗口<br/>邮箱 RPC"]
    end
    subgraph DEV["dev_clk 245.76 MHz（2 样点/时钟，128 bit/拍）"]
      ORXF["ORx 载荷 FIFO 512 KB<br/>(dev→pkt)"]
      DEC["orx_decim ÷1/2/4/8<br/>39 抽头半带"]
      SRC["ORX.SRC 选择<br/>0 JESD/1 斜坡/2 Tx 环回/3 DDR3"]
      INT["tx_interp ×1/2/4/8"]
      TSEL["Tx 源：主机流 / DDR3 回放"]
      TK["timekeeper 64 bit<br/>TDD / PPS"]
      ADIJTX["ADI jesd204_tx + TPL(DAC)<br/>L=4 M=4 F=2"]
      ADIJRX["ADI jesd204_rx + TPL(ADC)<br/>L=2 M=2 F=2"]
    end
    subgraph UI["MIG ui_clk 200 MHz"]
      MIG["MIG DDR3 1600 MT/s<br/>burst 区 960 MB @0x84000000"]
      BURST["burst_engine<br/>回放 + 采集 + 回读"]
    end
    subgraph CPU["sys_cpu 100 MHz"]
      MB["MicroBlaze<br/>jesd-bringup / kc705-cfgd"]
      PANEL["前面板 LED / LCD"]
    end
  end

  subgraph CARD["AD9378-2CE01B"]
    AD9528["AD9528<br/>VCXO 122.88 → 245.76 MHz<br/>SYSREF 960 kHz"]
    AD9378["AD9378-2 Talise<br/>Tx1/Tx2 400 MHz BW<br/>ORx1/ORx2 (单路)"]
  end

  LIB <-->|"PCIe Gen2 x4<br/>实测 C2H ≤983 MB/s 无丢包<br/>/1 链路上限 1.36–1.63 GB/s"| XDMA
  LIB <-->|"10GbE ≈1.24 GB/s"| UDP
  XDMA --- MUX
  UDP --- MUX
  MUX --> TXE --> TSEL --> INT --> ADIJTX
  ADIJTX == "4 lane × 9.8304 Gb/s<br/>2 × 491.52 MSPS" ==> AD9378
  AD9378 == "2 lane × 9.8304 Gb/s<br/>1 × 491.52 MSPS" ==> ADIJRX
  ADIJRX --> SRC --> DEC --> ORXF --> PKTZ --> C2HF --> MUX
  INT -. "SRC=2 数字环回" .-> SRC
  BURST <--> MIG
  BURST -- 回放 --> TSEL
  DEC -- "采集 (pk_data_r)" --> BURST
  BURST -- "回读 SRC=3" --> SRC
  MB -- "SPI / GPIO" --> AD9378
  MB -- SPI --> AD9528
  AD9528 -- "245.76 MHz GBTCLK1 + SYSREF" --> DEV
  REGS --- MB
  REGS --- MUX
```

### 4.1 每段速率

| 位置 | 采样率 | 每路字节率 | 时钟域 |
|---|---|---|---|
| AD9378 ↔ JESD lane | 491.52 MSPS（或 245.76） | lane 9.8304 Gb/s（8b/10b 后 7.86 Gb/s 有效） | 链路时钟 = 器件时钟 245.76 MHz |
| JESD TPL ↔ dp_core | 491.52 MSPS，2 样点/时钟 | 1966 MB/s / 通道 | dev_clk 245.76 MHz |
| 插值前 / 抽取后（主机速率） | 491.52 / N，N=1,2,4,8 | 1966 / N MB/s | dev_clk（带 valid） |
| ORx FIFO → 打包器 | 主机速率 | 同上 | dev → pkt 250 MHz |
| PCIe C2H / H2C | 主机速率 | Gen2 x4 理论 1.6 GB/s，实测见上 | userclk2 250 MHz |
| 10GbE | 主机速率 | ≈1.24 GB/s | 156.25 MHz |
| DDR3 突发 | 器件速率 | 写口 128 bit × 245.76 MHz = 3.93 GB/s；DDR3 峰值 12.8 GB/s | ui_clk 200 MHz |

### 4.2 时钟域

| 域 | 频率 | 来源 |
|---|---|---|
| dev_clk | 245.76 MHz | AD9528 OUT1 → GBTCLK1 → BUFG → axi_clkgen ×4/4；= JESD 链路时钟 |
| pkt_clk | 250 MHz | clk_wiz（来自 ui_clk）；dp_core 的 CDC 枢纽 |
| ui_clk | 200 MHz | MIG |
| sys_cpu | 100 MHz | MicroBlaze、AXI-Lite |
| PCIe userclk2 / userclk1 | 250 / 500 MHz | XDMA |
| eth | 156.25 MHz | Si5324 → 10G PCS/PMA coreclk_out |
| SFP TX/RXOUTCLK | 322.27 MHz | GTX |
| SYSREF / LMFC | 960 kHz / 15.36 MHz | AD9528（LMFC/16） |

交互式时钟树图：<https://claude.ai/artifact/BWsiXBeM53xvVZtc7B4AM3>（项目内私有链接）。

### 4.3 采集点（capture taps）

现有（不改 FPGA，通过 `ORX.SRC` + `ORX.DECIM` + burst 采集）：

| 采集点 | 怎么选 | 速率 |
|---|---|---|
| ORx JESD 口（TPL 输出） | `ORX.SRC=0, DECIM=0` | 器件速率 |
| ORx 抽取后、送接口前（`pk_data_r`） | `ORX.SRC=0, DECIM=n` | 主机速率 |
| Tx JESD 口（插值后、送 TPL 前 `dac_bus`） | `ORX.SRC=2, DECIM=0` | 器件速率 |
| 时间斜坡（采集通路自检） | `ORX.SRC=1` | 器件速率 |
| DDR3 回读 | `ORX.SRC=3` / `BURST.CTRL.READBACK` | — |

计划（BIST P1，FPGA `DBG` 块）：TAP0 `ORX_JESD`、1 `ORX_SRC`、2 `ORX_HOST`、3 `TX_JESD`、4 `TX_HOST`（插值前）、5 `TX_LB_SRC`、6 `RAMP`，支持双点同时采集（如 `TX_JESD` + `ORX_JESD` 做 DPD 对齐）。详见 [bist-debug-plan.md §2](docs/handover/bist-debug-plan.md)。

### 4.4 JESD204B 参数

| 链路 | 角色 | L | M | F | K | S | Np | lane 映射 |
|---|---|---|---|---|---|---|---|---|
| Tx | AD9378 deframer A | 4 | 4 | 2 | 32 | 1 | 16 | tx_data[0..3] = SERDIN0/3/2/1 |
| ORx | AD9378 framer B | 2 | 2 | 2 | 32 | 1 | 16 | rx_data[0..1] = SERDOUT0/1 |

---

## 5. 目录

| 路径 | 内容 |
|---|---|
| `docs/regmap/regmap.yaml`, `rpc.yaml` | 寄存器表与 RPC，**唯一来源**；改完运行 `tools/regmap/gen_regmap.py .` |
| `docs/protocol.md` | 包头、UDP 控制协议、邮箱 RPC |
| `docs/host.md` | 主机构建、Soapy 参数、use case、链路限速、缓冲、实时调度 |
| `docs/ad9378-2_review.md` | 对照 AD9378-2 数据手册、UG-1295、卡原理图的设计核查 |
| `docs/calibration.md` | Tx→ORx 校准测量（round 6） |
| `docs/handover/` | 交接文档：台架操作、BIST 设计、IIO 方案、分支状态 |
| `common/include/kc705/` | 主机与固件共用头文件（regmap/RPC 为生成文件） |
| `host/libkc705/`, `host/soapy/`, `host/sim/` | 主机库、SoapySDR 模块、FPGA+固件软件模型与 `kc705-sim` |
| `firmware/jesd-bringup/` | 当前上板固件：建链、校准命令、`align`、`cw`、`lo` |
| `firmware/kc705-cfgd/` | RPC 配置固件（sim 后端，Talise 后端待写） |
| `fpga/` | Vivado 2023.2 工程（ADI HDL hdl_2023_r2）、RTL、cocotb 仿真；见 [fpga/README.md](fpga/README.md) |
| `tools/kc705ctl/` | Python 配置工具 |
| `scripts/fetch_deps.sh` | 拉取固定版本的 ADI no-OS、XDMA 驱动、SoapySDR |

## 6. 快速开始

无硬件（仿真）：

```sh
cmake -S . -B build -G Ninja && ninja -C build && (cd build && ctest)
SOAPY_SDR_PLUGIN_PATH=build SoapySDRUtil --probe="driver=kc705,transport=mock"
```

FPGA：`fpga/README.md`（`cd fpga/projects/kc705_ad9378 && make`，MSI 上约 1 小时）。
上板：`firmware/jesd-bringup/README.md`；台架步骤（flash、启动顺序、XDMA 驱动、瀑布图）：[docs/handover/bench-operations.md](docs/handover/bench-operations.md)。

## 7. Talise / AD9378 参考资料

AD9378 是 ADI 定制型号，资料在 NDA 下，**本仓库不收录任何 NDA 或受版权保护的 PDF，只放公开链接**。AD9378-2 与 ADRV9008-2（Tx + ORx）同属 Talise 系列，公开资料可作参考：

| 资料 | 链接 |
|---|---|
| ADRV9009 产品页 / 数据手册 | <https://www.analog.com/en/products/adrv9009.html> · [ADRV9009.pdf](https://www.analog.com/media/en/technical-documentation/data-sheets/ADRV9009.pdf) |
| ADRV9008-2（发射 + 观测接收，最接近 AD9378-2） | <https://www.analog.com/en/products/adrv9008-2.html> · [ADRV9008-2.pdf](https://www.analog.com/media/en/technical-documentation/data-sheets/ADRV9008-2.pdf) |
| UG-1295 ADRV9008-1/ADRV9008-2/ADRV9009 硬件参考手册（Talise User Guide） | [ug-1295.pdf](https://www.analog.com/media/en/technical-documentation/user-guides/adrv9008-1-w-9008-2-w-9009-w-hardware-reference-manual-ug-1295.pdf) |
| ADI Linux 驱动文档 adrv9009 | <https://analogdevicesinc.github.io/linux/drivers/iio-transceiver/adrv9009.html> |
| ADI HDL（hdl_2023_r2）/ no-OS（Talise API 示例 `projects/adrv9009`） | <https://github.com/analogdevicesinc/hdl> · <https://github.com/analogdevicesinc/no-OS> |
| AD9528 时钟芯片 | <https://www.analog.com/en/products/ad9528.html> |
| KC705 用户指南 UG810 | <https://docs.amd.com/v/u/en-US/ug810_KC705_Eval_Bd> |
| XDMA PG195 / 驱动 | <https://docs.amd.com/r/en-US/pg195-pcie-dma> · <https://github.com/Xilinx/dma_ip_drivers> |

Talise API 与 ARM/stream 镜像使用 ADI 各自的许可证，不在仓库内，由 `firmware/jesd-bringup/scripts/fetch_talise.sh` 拉取。分发前请看 [LICENSES.md](LICENSES.md)。
