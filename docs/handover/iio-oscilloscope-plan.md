# KC705+AD9378 接入 IIO Oscilloscope 架构方案

2026-12-11 · Yang（状态：暂不实施，仅存档）

推荐先做主机侧桥接：在 Ubuntu 主机上写一个 libiio 后端模块 libiio-kc705.so，用官方 iiod 的 -u 参数把它发布成网络 IIO context。IIO Oscilloscope 用 ip: 连接即可，FPGA 和 MicroBlaze 固件都不用改，现有 10GbE/PCIe 数据通路和 DDR3 突发采集直接复用。板子独立联网（不依赖 PC）的需求留到第二阶段，用 MicroBlaze + lwIP + no-OS iiod 走板载 1G 口。

## ADI 官方在无 ARM 平台上的做法

ADI 对 MicroBlaze 载板（KC705、VC707、KCU105、VCU118）只有两条官方路线，都不是“MicroBlaze 裸机 + 千兆网 iiod”。

| 路线 | 怎么做 | 数据通路 | 对我们的意义 |
| --- | --- | --- | --- |
| MicroBlaze 跑 Linux | 内核编成 simpleImage（如 simpleImage.kcu105\_fmcdaq2、simpleImage.vcu118\_ad9084），用 xsct 下载；网口走 xilinx\_axienet，板上跑标准 iiod，IIO Oscilloscope 用 ip: 连 | axi\_dmac 写 DDR，内核 IIO buffer，iiod 走 TCP | 功能最全（adrv9009 内核驱动 + IIO Osc 插件），但要放弃自研 kc705-cfgd 和 dp\_core 数据通路 |
| no-OS + IIOD | no-OS 工程里 IIOD=y，iio\_app 起 tinyiiod；Xilinx 平台只编了 UART 传输（xilinx\_uart，默认 115200），IIO Osc 用 serial: 连 | axi\_dmac 抓到静态数组（ad9081 工程 MAX\_ADC\_BUF\_SAMPLES），再经 UART 发 | 能控制寄存器、能抓小包，带宽只有约 11 KB/s；adrv9009 的 MicroBlaze 版（headless\_mb.c）只导出 axi\_adc/axi\_dac，没有 PHY 属性 |

- ADI HDL 的 KC705 基础设计用的是 axi\_ethernetlite（MII，100 Mb/s），VCU118 才用 axi\_ethernet（SGMII 1G）。
- no-OS 的 lwIP 网络层（network/lwip\_raw\_socket）目前只配了 ADIN1110/ADIN1140 网卡，跑在 Maxim/STM32 上；Xilinx 平台没有现成的 lwIP 粘合层，要自己写。
- libiio 主干 2026 年新增了“UDP sample stream”（控制走 iiod TCP，数据走 UDP），但客户端只在 daqiri: 后端里实现，依赖 CUDA，还没发布，IIO Oscilloscope 用不上。

## 方案对比

主机桥接（A）是唯一不动 FPGA、不动固件、马上能在 kc705-sim 上测的方案；B 是将来要“板子自己上网”时的正解；C 是 ADI 的官方完整路线，但和我们现有架构冲突最大。

| 方案 | IIO 服务端在哪 | 控制面 | 数据面 | FPGA 改动 | 估计工作量 | 主要问题 |
| --- | --- | --- | --- | --- | --- | --- |
| A 主机桥接（推荐） | Ubuntu 主机：官方 iiod -u kc705: + 自写 libiio 后端模块 | 后端把 IIO 属性翻译成 KCTL 寄存器读写 + MBOX RPC（LO、增益、衰减、profile） | 10GbE UDP 或 PCIe 进主机，iiod 再用 TCP 发给 IIO Osc | 无 | 2～3 周 | 必须有一台 PC 接着板子；libiio v1 后端接口还算半公开 API，要锁版本 |
| B MicroBlaze + lwIP + no-OS iiod | 板上 MicroBlaze，板载 1G 网口 | no-OS iio 属性回调直接调 Talise API（和 kc705-cfgd 同一份代码） | BURST 采集到 DDR3，MicroBlaze 用 lwIP TCP 发出，约 10～25 MB/s | 加 1G MAC（AXI 1G/2.5G Ethernet 要 TEMAC 付费 license；或用 verilog-ethernet 的免费 1G MAC + 自写 lwIP netif 驱动） | 4～6 周 | Xilinx 版 lwIP 粘合层要自己写；MicroBlaze TCP 慢；MAC license |
| C MicroBlaze 跑 Linux（ADI 官方） | 板上 Linux，标准 iiod | ADI 内核 adrv9009 驱动（支持 adrv9008-2，最接近 AD9378） | 要换成 axi\_dmac + 内核 IIO buffer，Linux 上 iiod 约几 MB/s | 大：MMU 版 MicroBlaze、axi\_dmac、axi\_ethernet、设备树 | 6～10 周 | 等于推翻 kc705-cfgd 和 dp\_core 数据通路，PCIe/10GbE 两条主机路径也要重新接 |
| D 控制 TCP + 数据 FPGA 硬件 UDP | 任一处的 iiod + FPGA 直接发 UDP 数据 | 同 A 或 B | libiio 新的 UDP sample stream 格式（16 字节头），可到 10GbE 线速 | dp\_core 改包头格式 | 待定 | 客户端只有 daqiri: 后端（要 CUDA、仅接收、未发布），IIO Osc 不支持；先观望 |

A 和 B 不冲突：A 的后端模块定义的设备名、通道名、属性名，B 阶段在 no-OS 里照抄即可，IIO Osc 这边看不出区别。

## 推荐架构：主机桥接

```
IIO Oscilloscope（本机或局域网另一台电脑）
        │ ip:主机地址（TCP 30431）
        ▼
┌──────────────────────── Ubuntu 主机 ────────────────────────┐
│ iiod -u kc705:  ──►  libiio-kc705.so  ──►  libkc705          │
│ （ADI 官方，不改）    （新写：IIO 设备模型）  （已有：UDP/PCIe、RPC、Burst）│
└──────────────────────────────────────────────┬──────────────┘
                                               │ 10GbE UDP 或 PCIe x8
┌──────────────────── KC705（不改）────────────▼──────────────┐
│ MicroBlaze kc705-cfgd ◄── MBOX ── dp_core（KCTL 寄存器、ORx/Tx 包、BURST DDR3）│
│        │ SPI                          │ JESD204B             │
│        └──────────► AD9378（2 Tx + 2 ORx）◄┘                 │
└──────────────────────────────────────────────────────────────┘
```

新写的只有 libiio-kc705.so 这一块；它把 IIO 属性和 buffer 翻译成现有的 KCTL/RPC/数据包。IIO Osc 可以跑在 Ubuntu 主机本机（ip:localhost），也可以跑在局域网里另一台电脑上。

## 吞吐预估

IIO Oscilloscope 是“抓一帧、画一帧”的快照工具，不需要连续流；关键是单帧传输时间。任何网口都扛不住 491.52 MSPS 连续流（2 路 sc16 = 3.93 GB/s），所以高采样率一律走 BURST 模式先抓进 DDR3 再慢慢传。下表帧 = 1M 采样点 × 2 路 ORx sc16 = 8 MB。

| 链路 | 可用带宽 | 8 MB 帧耗时 | 能连续跑的最高采样率（2 路 sc16） | 数据依据 |
| --- | --- | --- | --- | --- |
| PCIe Gen2 x8（XDMA）→ 本机 iiod → localhost | 约 3 GB/s | 约 3 ms | 245.76 MSPS（sc12 可到 491.52） | 仓库 docs/host.md |
| 10GbE UDP → 本机 iiod → localhost | 约 1.1 GB/s | 约 8 ms | 122.88 MSPS | 线速估算 |
| 主机 iiod → 局域网 1G → 另一台电脑的 IIO Osc | 约 110 MB/s | 约 0.08 s | 约 13 MSPS | 线速估算 |
| MicroBlaze lwIP TCP，板载 1G（方案 B） | 约 10～25 MB/s | 0.3～0.8 s | 不适用，只做快照 | 经验值，未实测 |
| MicroBlaze Linux iiod（方案 C） | 约 2～10 MB/s | 1～4 s | 不适用 | 经验值，未实测 |
| no-OS UART 115200（ADI 默认） | 约 11 KB/s | 约 12 分钟 | 不适用 | 115200/10 |

结论：只要数据走现有的 10GbE 或 PCIe 进主机，IIO Osc 在同一台机器上可以做到每秒十几帧以上，瓶颈是 IIO Osc 自己画图。板载 1G 走 MicroBlaze 只适合不接 PC 时的便携观察。

## 需要的改动（方案 A）

FPGA 和 MicroBlaze 固件零改动；全部工作在主机侧新增目录 host/libiio-kc705/，复用 libkc705 的传输层、RpcClient 和 Burst。

**IIO 设备模型**：名字照抄 Linux adrv9009 驱动，这样 IIO Osc 的 ADRV9009 插件能认出来（插件认 adrv9009-phy、axi-adrv9009-tx-hpc、axi-adrv9009-rx-obs-hpc）。

| IIO 设备 | 内容 | 落到哪里 |
| --- | --- | --- |
| adrv9009-phy | TRX LO 频率、Tx1/Tx2 hardwaregain（衰减）、ORx 增益、sampling\_frequency、profile 名、ensm\_mode、calibrate 等属性 | MBOX RPC：SET\_LO/GET\_LO、SET\_TX\_ATTEN、SET\_ORX\_GAIN、PROFILE\_LOAD、CAL\_RUN、TEMPERATURE（都已在 rpc.yaml） |
| axi-adrv9009-rx-obs-hpc | in\_voltage0\_i/q、in\_voltage1\_i/q，le:S16/16，可开 buffer | 小帧直接读 ORx 流；大帧或高采样率用 BURST.MODE=CAPTURE 抓到 DDR3 再读回 |
| axi-adrv9009-tx-hpc | out\_voltage0–3（Tx1/Tx2 的 I/Q），可开 cyclic buffer；DDS 属性先做成主机生成单音后下载 | 循环 buffer → BURST 播放（DDR3）；非循环 → TX 流 |
| 寄存器调试 | direct\_reg\_access debug 属性 | KCTL READ/WRITE |

**主机软件**

- libiio-kc705.so：基于 libiio v1 公开的 iio-backend.h，作为模块放到 \<libdir>/libiio/，URI 如 kc705:udp=192.168.10.2 或 kc705:pcie=0。
- 打包：systemd 跑 iiod -u kc705:…，Avahi 广播，IIO Osc 里自动发现。同一个模块还能让 pyadi-iio、GNU Radio gr-iio、iio\_info 直接用。
- 测试：对着现有 kc705-sim 跑 iio\_info / iio\_readdev / iio\_attr 自动化测试，不等硬件。

**方案 B 额外需要**（第二阶段才做）：BD 里加 1G MAC（KC705 板载 PHY 是 Marvell 88E1111，默认 GMII）；Xilinx lwIP raw API 上实现 no-OS 的 tcp\_socket 接口；kc705-cfgd 主循环里并入 iio\_app 轮询；DDR3 前 64 MB 里划 lwIP 缓冲区。

## 分阶段计划

1. 第 1 阶段，约 2～3 周：libiio-kc705 后端 + iiod 打包，先在 kc705-sim 上让 IIO Osc 显示模拟单音，再上真板 10GbE。验收：IIO Osc 用 ip: 连上，能调 LO 和 Tx 衰减，ORx 时域/频域图正常。
2. 第 1.5 阶段，约 1 周：Tx cyclic buffer 接 BURST 播放，IIO Osc 的 DDS/文件发射能用；做 FPGA 内 FFT（fft\_plan.md）时顺带导出为 IIO 设备。
3. 第 2 阶段（可选），约 4～6 周：方案 B，板子插网线即是 ip:kc705.local，不依赖 PC。设备模型与第 1 阶段一致。

工作量按一个人全职估计，不含硬件调通 Talise 本身的时间。

## 风险和待定问题

- IIO Osc 的 ADRV9009 插件也会找 Rx 设备（axi-adrv9009-rx-hpc）和大量 phy 属性，AD9378 没有 Rx。插件可能只部分可用；通用的波形/频谱窗口不受影响。做完第 1 阶段再决定要不要补属性。
- libiio v1 的 iio-backend.h 虽然安装为公开头文件，但版本间可能变。要锁定 libiio 版本，并和 IIO Osc 用同一版。IIO Osc 主干已是 libiio v1 API（iio\_stream\_get\_next\_block）。
- 方案 B 的 1G MAC：AXI 1G/2.5G Ethernet Subsystem 内含 TEMAC，需要单独付费 license，现在的 Vivado 60 天试用不包含它（按经验，未在你的 license 文件上核对）。替代是 verilog-ethernet 的 1G MAC（MIT，已经在用它的 10G 部分）。axi\_ethernetlite 免费但只有 100 Mb/s。
- 方案 B 的 MicroBlaze TCP 吞吐是经验值，实际取决于主频、cache 和是否有 DMA。
- IIO Osc 在 macOS 上的安装未核实；稳妥的是直接在 Ubuntu 主机上跑 IIO Osc，或者用 Windows 安装包通过局域网连。
- 待定：第 2 阶段是否真的需要（板子是否会脱离 PC 使用）。

## 参考来源

- [no-OS 仓库](https://github.com/analogdevicesinc/no-OS)：iio/iio\_app/iio\_app.c（UART/lwIP/Linux socket 传输分支）、network/lwip\_raw\_socket/netdevs（只有 ADIN1110/ADIN1140）、projects/ad9081/src/app.c、projects/adrv9009/src/app/headless\_mb.c
- [ADI HDL hdl\_2023\_r2 KC705 基础设计](https://github.com/analogdevicesinc/hdl/blob/hdl_2023_r2/projects/common/kc705/kc705_system_bd.tcl)（axi\_ethernetlite MII）和 [VCU118 基础设计](https://github.com/analogdevicesinc/hdl/blob/hdl_2023_r2/projects/common/vcu118/vcu118_system_bd.tcl)（axi\_ethernet SGMII）
- [ADI 文档仓库](https://github.com/analogdevicesinc/documentation)：ad-fmcdaq2-ebz MicroBlaze quickstart、ad9084\_ebz MicroBlaze quickstart、eval-ad9081 VCU118 quickstart（Linux simpleImage + iiod，或 no-OS + UART 115200）
- [libiio 主干](https://github.com/analogdevicesinc/libiio)：include/iio/iio-backend.h、iiod -u 选项、iiod-udp-stream.h、doc/source/daqiri-backend.md
- [IIO Oscilloscope 主干](https://github.com/analogdevicesinc/iio-oscilloscope)：plugins/adrv9009.c 的设备名
- [ADI Linux adrv9009 驱动](https://github.com/analogdevicesinc/linux/blob/main/drivers/iio/adc/adrv9009.c)：支持 adrv9009、adrv9008-1、adrv9008-2
- 本仓库 docs/protocol.md、docs/regmap/、firmware/kc705-cfgd/README.md、fpga/README.md
