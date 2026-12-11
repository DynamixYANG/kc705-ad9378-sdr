# FPGA：KC705 + AD9378

单一镜像同时包含 **PCIe Gen2 x8（XDMA）** 和 **SFP+ 10GbE（UDP）** 两种主机接口，运行时由寄存器选择；
JESD204B 链路、DDR3 突发播放/采集、时间戳 Tx/ORx、TDD 控制都在同一工程里。

- 工具：**Vivado 2023.2**（ADI hdl_2023_r2 要求这个版本，别的版本会报版本检查错误）
- 器件：XC7K325T-2FFG900C（KC705 Rev C 及以后）
- 子卡：AD9378-2 客户评估卡 AD9378-2CE01B，接 **FMC HPC**；2 Tx + 1 路 ORx（ORx1/ORx2 二选一），无 Rx
- JESD204B：Tx = deframer A，L=4 M=4 F=2 K=32 S=1 Np=16；ORx = framer B，L=2 M=2 F=2 K=32 S=1 Np=16。
  两条链路 lane 速率都是 20 × IQ 速率：491.52 MSPS 时 9.8304 Gb/s，器件时钟 245.76 MHz
- AD9378-2 同一时刻只有一路 ORx 工作（Talise User Guide v4.11 p.7、p.262），ORx 带宽 >200 MHz 时输入在初始化时固定（p.222）

## 目录

| 路径 | 内容 |
|---|---|
| `rtl/` | 自研 RTL：数据通路核心 `kc705_dp_core.v`、寄存器、Tx/ORx、突发引擎、UDP 传输层、BD 包装 `bd/kc705_dp_bd.v` |
| `projects/kc705_ad9378/` | Vivado 工程：`system_project.tcl`、`system_bd.tcl`（BD）、`ad9378_bd.tcl`（JESD 部分）、顶层、约束、Makefile |
| `tb/` | cocotb 仿真（Icarus），全部测试在云端已通过 |
| `scripts/` | `fetch_fpga_deps.sh`（拉取开源依赖）、`gen_fmc_xdc.py`（生成 FMC 引脚约束）、`gen_regmap_vh.py` |
| `docs/fft_plan.md` | 可选的 FPGA 内 FFT 方案 |
| `ext/` | 开源依赖（不提交，用脚本拉取）：ADI hdl、verilog-ethernet / axis / axi |

## 一、准备（Ubuntu 22.04）

```bash
# 1. Vivado 2023.2 安装后
source /tools/Xilinx/Vivado/2023.2/settings64.sh
# KC705 板卡文件 Vivado 自带；XDMA、10G PCS/PMA (ten_gig_eth_pcs_pma)、MIG 都不需要额外 license

# 2. 拉取依赖（固定版本，可重复执行）
cd kc705-ad9378-sdr/fpga
./scripts/fetch_fpga_deps.sh
```

## 二、编译比特流

```bash
cd fpga/projects/kc705_ad9378
make            # 先编译用到的 ADI IP 库，再建工程、综合、实现、出比特流和 .xsa
```

- 全程大约 1–1.5 小时（8 核机器）。日志：`ad9378_kc705_vivado.log`。
- 产物：
  - `ad9378_kc705.runs/impl_1/system_top.bit`
  - `ad9378_kc705.sdk/system_top.xsa`（给固件 / Vitis 用）
- 只想看 Block Design：`vivado ad9378_kc705.xpr`，打开 `system.bd`。
- `make clean` 清工程；`make clean-all` 连 ADI 库一起清。
- 版本号：Makefile 会把当前 git 短哈希写进 `GIT_HASH` 寄存器，编译时间写进 `BUILD_TIME`。

### 第一次编译可能要改的地方（云端没有 Vivado，以下没法提前验证）

| 位置 | 风险 | 处理办法 |
|---|---|---|
| `system_bd.tcl` XDMA 参数 | 2023.2 里个别 CONFIG 名称可能不同 | 日志里会有 `CONFIG.xxx does not exist`，在 GUI 里打开 XDMA，看正确名称后改脚本 |
| `system_bd.tcl` 10G PCS/PMA 端口 | 端口名按 PG068 写的，SupportLevel=1 时可能有出入 | 看报错的端口名，对照 IP 的实际端口改 `ad_connect` |
| `host_slave_segs` 地址分配 | 地址段名匹配规则是推测的 | 报错时在 Address Editor 里看段名 |
| `system_constr.xdc` 时钟组 | 通过 dp_core 的时钟引脚找时钟 | 若 `get_clocks` 为空，`report_clocks` 后改成具体时钟名 |

把 `*_vivado.log` 末尾的报错发给我，我直接改脚本并提交。

## 三、仿真（不需要 Vivado）

```bash
sudo apt install iverilog
pip install -r fpga/tb/requirements.txt   # cocotb 2.x, cocotbext-axi/eth, pytest
cd fpga/tb && python3 -m pytest -q test_*.py
```

覆盖：寄存器读写/读掩码、时间基准与 PPS、TDD、Tx 定时发送、ORx 打包、UDP 控制/数据通路（含 ARP、DISCOVER）、
DDR3 突发上传→触发播放+采集→回读，以及整链 Tx → 数字回环 → ORx 的逐样点比对。
`test_resample.py` 和 `test_dp_core.py::test_resample_loopback` 覆盖 FPGA 速率转换（`rtl/dsp/`：ORx 抽取、
Tx 内插 /2 /4 /8，39 抽头半带级联）：通带增益、混叠/镜像抑制、输出速率、时间戳延迟补偿。
半带系数由 `scripts/design_halfband.py` 生成，`--check` 校验 `hb_coef.vh`。速率转换未跑过 Vivado 时序。

## 四、地址与引脚（固件 / 主机需要的信息）

### 主机寄存器窗口（128 KB，三方共享）

MicroBlaze、PCIe BAR0（XDMA AXI-Lite，BAR 翻译到 0x7C000000）、UDP 控制口看到的是同一块：

| 偏移 | 模块 |
|---|---|
| 0x00000 | 数据通路寄存器（`docs/regmap/regmap.yaml`） |
| 0x10000 | Tx `axi_adxcvr` |
| 0x11000 | ORx `axi_adxcvr` |
| 0x12000 | Tx TPL（DAC），8 KB |
| 0x14000 | Tx `axi_jesd204_tx`，16 KB |
| 0x18000 | ORx `axi_jesd204_rx`，16 KB |
| 0x1C000 | ORx TPL（ADC，M=2：选中的 ORx 输入的 I/Q） |

MicroBlaze 地址：窗口 0x7C000000；`axi_clkgen`（器件时钟）0x43C00000；其余（UART、IIC、SPI、GPIO、sysid…）同 ADI KC705 基础工程。

### DDR3

- MicroBlaze 看到 DDR3 在 0x80000000。**前 64 MB 留给固件**，突发引擎使用 0x84000000 起的 960 MB。
- 突发寄存器里的基址/长度是相对 0x84000000 的偏移，按 64 字节对齐。

### 中断（MicroBlaze INTC）

| 号 | 来源 |
|---|---|
| 12 | 数据通路邮箱（主机命令） |
| 13 | Tx JESD |
| 14 | ORx JESD |

### SPI 片选、GPIO

| 信号 | 连接 |
|---|---|
| `spi_csn[0]` | AD9378 |
| `spi_csn[1]` | AD9528 |
| GPIO 59 / 58 | AD9528 RESET_B / SYSREF_REQ |
| GPIO 60 | TDD 的 ORx 使能送到哪个脚：0 = ORX1_ENABLE，1 = ORX2_ENABLE（固件随 ORX_SELECT 设置） |
| GPIO 57 / 56 | TX1 / TX2 ENABLE（与 TDD 输出相或） |
| GPIO 55 / 54 | 卡上网名 RX1 / RX2_ENABLE = AD9378-2 的 ORX1 / ORX2_ENABLE（M5 / M7，Talise 用 `TAL_ORX_USES_RX_PINS`）；不要同时拉高 |
| GPIO 53 / 52 / 51 | TEST / RESET_B / GPINT |
| GPIO 50…32 | AD9378 GPIO_00…18（顺序同 ADI adrv9009 工程） |
| GPIO 16…0 | KC705 拨码 SW 3…0、按键 N/E/S/W/C 8…4、LED 0…7 是 16…9。LED 和 LCD 默认由 FPGA 前面板逻辑驱动，`PANEL.CTRL` 置位才交还给这里和 axi_gpio_lcd |

### 前面板（LED / LCD1602，`rtl/panel/`，寄存器块 PANEL 0x9000）

| LED | 含义 |
|---|---|
| 0 | PCIe 链路 up |
| 1 | Tx JESD 同步（AD9378 SYNC~ 为高） |
| 2 | ORx JESD 同步（FPGA SYNC~ 为高） |
| 3 | Tx 有数据送进 DAC（至少亮 50 ms） |
| 4 | ORx 有数据送往主机（至少亮 50 ms） |
| 5 | SFP 链路 up |
| 6 | 有锁存的错误，2 Hz 闪 |
| 7 | 心跳，JESD 器件时钟在跑 |

LCD 每秒刷新：`TX  dddd.dd MB/s` / `ORX dddd.dd MB/s`。这是 JESD 口上已使能通道的有效数据率：Tx 是插值之后、ORx 是抽取之前，断流的时钟不计。
有锁存错误时，LCD 每秒在速率页和错误页 `ERR TXJ ORJ PCIE` / `UF SEQ LATE OVF` 之间切换，错误页只显示发生过的项。
错误一直锁存，写 `PANEL.ERRORS` 或按中间键 SW_C 清除；jesd-bringup 建链或重建链后会自动清一次。

### 其他板级

- **Si5324**（SFP 参考时钟）：上电后输出无效，**固件必须通过 I2C 把它配置为 156.25 MHz**，否则 10GbE 不会起来。
- SFP+：GTX X0Y10（H2/H1、G4/G3），参考时钟 L8/L7。
- PCIe：x8 金手指，参考时钟 U8/U7，PERST# G25。
- USER_SMA_GPIO_P（Y23）= PPS 输入，USER_SMA_GPIO_N（Y24）= PA 控制输出。
- JESD 通道映射：Tx 逻辑通道 {0 3 2 1}（tx_data[0..3] = SERDIN0/3/2/1）；ORx 2 条 lane：rx_data[0] = SERDOUT0（DP1_M2C），
  rx_data[1] = SERDOUT1（DP2_M2C）。**AD9378 framer B：serializerLanesEnabled = 0x3，ORx 第 n 路放到 SERDOUTn**。SERDOUT2/3 不用。

## 五、上板前要核对的硬件问题

1. `system_constr.xdc` 里标 `CHECK` 的引脚（SFP_LOS、SFP_TX_DISABLE、USER_SMA）对照你手上 KC705 版本的原理图确认一遍。
2. FMC 引脚按 AD9378-2CE01B 原理图（P801）+ KC705 HPC 引脚表生成（`scripts/gen_fmc_xdc.py --check` 可复核）。
   和 ADRV9009-W 不同的 6 根：TEST = D11，GPIO_18 = D12，GPIO_14/13 = G30/G31，GPIO_17/16 = G2/G3（CLK1_M2C）。
3. 用到 FMC HPC 的 DP0–DP3（4 条 Tx + 2 条 ORx，都在 quad 118，共用 QPLL）。
4. AD9528 OUT1 必须给 FMC GBTCLK1 输出 245.76 MHz，SYSREF 走 FMC 差分对（见 `fmc_constr.xdc`）。GBTCLK0 在卡上是 DNI。
5. 约束按 VADJ = 2.5 V（LVDS_25 / LVCMOS25）。卡上的 VDD_INTERFACE 由电源模块产生，也必须是 2.5 V（AD9528 的 SPI/控制线电平转换器和
   AD9378 GPIO 都参考它）。
6. 子卡要外接 5–12 V 电源（P501，PJ-202A，中心正极，2 A），电源模块由 FMC PG_C2M（D1）使能。
7. 外部参考可不接：J401 → T401 → AD9528 REFA（REF_SEL 接地），REFB 未连接。板载 122.88 MHz VCXO（Y401）给 PLL2。
   `clock_source=internal` 时，AD9528 驱动必须让 PLL1 不使用参考（VCXO 自由运行，VCXO_VT 不能被拉到一端），
   只锁 PLL2；`external` 时 PLL1 锁 J401 的 10 MHz。频率精度由 VCXO 决定，多板同步需要外部参考。
