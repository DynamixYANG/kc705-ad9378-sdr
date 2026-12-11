# 台架操作手册（交接）

2026-12-11 · 记录在真板上摸索出来的操作顺序和坑。仓库里其他文档讲设计，这里讲怎么把板子跑起来。

## 1. 机器分工

| 机器 | 用途 |
|---|---|
| MSI 构建服务器（i7-14700K，WSL2 Ubuntu 22.04） | Vivado 2023.2 编译。Enterprise 60 天评估许可绑定在这台的网卡上，**2027-02-09 到期**。综合/实现用 26 线程（留 2 个给 Windows）：`maxThreads`、`-jobs` 都按这个设 |
| ThinkCentre M910x（i7-6700，Ubuntu 22.04） | KC705 所在的 PCIe 主机，接 JTAG 和 UART。只做烧写、调试、跑主机软件，**没有** Vivado 许可证（硬件管理器不需要） |

注意：Vivado 2026.x 的免费 Basic 许可**不能**用于 2023.2。到期前的选择：换 Vivado 2026.x（免费版支持 XC7K325T，但要把 ADI HDL 从 hdl_2023_r2 移植过去），或者向卖家/AMD 申请 KC705 替换 voucher。

## 2. KC705 启动方式（BPI flash）

* 拨码 **SW13 = 0 0 0 1 0**：从 BPI flash 加载。SW13 的 A25/A24 选择 flash 区域，**烧写时保持 00**。原厂演示镜像（偏移 0）已被覆盖。
* 上电顺序：先给 KC705 上电，等 DONE 灯亮，**再**开 M910x。这样 BIOS 枚举时 FPGA 已经在，PCIe 训练到 Gen2 x4。

### 换新比特流（不冷启动）

1. 用 JTAG 把新 bit 写进 BPI flash。
2. JTAG 让 FPGA 从 flash 重新加载（不是直接下载 bit）。
3. M910x 热重启（`reboot`），重新枚举 PCIe。
4. MicroBlaze 固件用 JTAG 下载（`xsct`：`dow jesd_bringup.elf; con`）。JTAG 只用于加载固件。

直接 JTAG 下载 bit 再热重启，Gen2 x4 训练不稳定，不要这样做。保持 Gen2 x4，不要降速率。

## 3. 建链与射频

* UART 115200（M910x 上的 USB-UART）。固件 `firmware/jesd-bringup`，命令见其 README：`init`、`relink`、`status`、`radio`、`lo <MHz>`、`cw`、`align`、`txpwr`、校准命令。
* 推流前 AD9378 射频必须打开（UART `radio`）。
* Tx 建链偶发失败（约 1/5，deframer FS 丢失）：`5bd9694` 起固件按固定顺序建链并最多重试 5 次，待上板确认。
* 判断结果优先用板子读回（UART `status`、寄存器）而不是看 LED。

## 4. PCIe / XDMA 驱动

* XDMA 驱动开机自动加载，`poll_mode=1`，`/dev/xdma*` 无需 sudo。**内核升级后要重新编译驱动。**
* **流或请求进行中不要 `rmmod xdma`**：曾导致内核挂死。
* 不要把 XDMA 的 poll / 完成线程（`cmpl_status_th*`）设成 SCHED_FIFO：它们会空转，导致 ORx 丢包、Tx 欠载。只给 libkc705 自己的收/发线程实时优先级（`docs/host.md` 的 rtprio 设置）。
* ORx 载荷 FIFO 512 KB + 实时优先级接收线程；Tx FIFO 256 KB（512 KB 会挤掉 FFT 的 BRAM）。DDR3 环形缓冲留到以后。

实测（`2829c98` 镜像，Gen2 x4）：

| 方向 | 速率因子 | 结果 |
|---|---|---|
| C2H | ORX.DECIM /8 | 245.9 MB/s，无丢包 |
| C2H | /4 | 491.8 MB/s，无丢包 |
| C2H | /2 | 983.5 MB/s，无丢包（FIFO HWM 91%） |
| C2H | /1 | 需要 1966 MB/s，实测 1.36–1.63 GB/s，链路上限 |
| H2C | TX.INTERP x8 / x4 / x2 | 16 个 AIO 并发时无欠载（x2 只有启动时 1 次） |
| H2C | x1 | 链路上限 |

## 5. 台架脚本

`firmware/jesd-bringup/run/` 在分支 `claude/orx-buffering-7`（提交 `bdd70b6`）上：`load*.tcl`（JTAG 加载 bit + 固件）、`xdma_load*.sh`、`pcie/run_c2h*.sh` / `run_h2c*.sh`（吞吐测试）、`txprbs.py`、`meas.sh` / `spectrum.py` / `align.py`。路径写死为台架机 `/home/yang/...`。`tx_rt_sudo.sh` 给 `cmpl_status_th` 设实时优先级，已知有害，不要用。

## 6. ORx 实时瀑布图

```
~/work/orx-viewer/run_orx_waterfall.sh <LO_MHz>
```

C 程序从 `/dev/xdma0_c2h_0` 收数据，Python 画瀑布图。开 GUI 时大约每秒 1–2 次丢包（i7-6700 CPU 不够）。代码在分支 `claude/orx-waterfall-viewer` 的 `tools/orx-viewer/`。

## 7. 软件现状的限制

* `kc705-cfgd` 只有 sim 后端，所以 SoapySDR / gqrx / `kc705ctl` 现在打不开真板。真板只能用 jesd-bringup 的 UART 控制台 + 直接读 `/dev/xdma*`。
* gqrx 即使有了后端，i7-6700 也撑不住 245.76 MSPS，需要 FPGA 抽取。

## 8. 校准现状

* `docs/calibration.md` 是 round 6 的测量（镜像 -32 dBc 左右）。之后用 LO 偏移把 ORx 自身镜像和 Tx 镜像分开，Tx 镜像实际 **-54…-61 dBc**，LOL 约 -55…-65 dBFS（接近噪底）。ORx 镜像只有 -25 dBc（ORx1 QEC 一直 0%）。结果、方法和指标在分支 `claude/tx-cal-spec` 的 `firmware/jesd-bringup/scripts/cal/TX_CAL_NOTES.md`。
* 跟踪校准（Tx QEC / LOL）只在 ORx 关闭时推进，连续采集 ORx 时不收敛；Tx 校准暂停。
