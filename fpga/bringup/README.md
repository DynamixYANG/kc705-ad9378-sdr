# KC705 + AD9378 硬件 bring-up 测试工程

这是一个独立的最小 FPGA 工程，用来在做完整设计之前确认硬件平台是通的：MicroBlaze 通过 UART 控制台，
经 SPI 读写 AD9378 和 AD9528，配置时钟芯片并检查锁定，在 FPGA 里测量各路参考时钟频率，
并检查复位、SYSREF_REQUEST、GPIO、JESD SYNC 等控制线。工程不用 ADI 的 IP 和 Talise API，
只用 Xilinx 标准 IP，出错时更容易定位。

上电后固件会自动跑一遍完整自检，打印每一项的 PASS/FAIL，然后进入命令行，可以手动读写寄存器、
单独翻转引脚。

## 前提假设（请先核对）

| 项目 | 假设 | 不符时改哪里 |
|---|---|---|
| 子卡引脚 | AD9378-2CE01B 子卡：与 ADI ADRV9009-W/PCBZ 基本一致（AD9528 时钟芯片，SPI CS0 = AD9378，CS1 = AD9528），但 TEST、GPIO_13/14/16/17/18 共 6 根不同，已按子卡原理图修正 | `constr/fmc_ad9378.xdc`（只改这一个文件） |
| 插座 | KC705 的 FMC HPC（J22） | 同上 |
| VADJ | 2.5 V（KC705 出厂默认） | 板上 VADJ 设置 |
| AD9528 | VCXO 122.88 MHz，OUT13 = AD9378 DEV_CLK，OUT1 = FPGA_REF_CLK（GBTCLK1），OUT12/OUT3 = SYSREF | `sw/src/ad9528.c` |
| 工具 | Vivado / Vitis 2023.2（与 ADI hdl_2023_r2 一致） | 其他版本多半也能跑，脚本会提示 |

引脚表是从 ADI hdl_2023_r2 `projects/adrv9009/zc706/system_top.v` 的 FMC 引脚定义，
经 `projects/common/kc705/kc705_fmc_hpc.txt` 换算到 KC705 的封装管脚得到的，每行注释里都写了 FMC 引脚号。

## 测试内容

| 步骤 | 测什么 | 通过标准 |
|---|---|---|
| 1 FPGA 平台 | AXI 总线、自定义模块 ID/scratch 读写、比特流时间戳 | 读写一致 |
| 2 I2C 与子卡身份 | PCA9548 I2C 开关、Si570、Si5324 器件号、子卡 FMC FRU EEPROM（厂家/型号/序列号） | 器件应答；FRU 校验和正确（没有 FRU 只给 WARN） |
| 3 板载时钟 | 200 MHz 系统时钟（计数器自检）、Si570 156.25 MHz | 误差 ≤ 10 / 200 ppm |
| 4 AD9528 | 硬复位、SPI 读芯片 ID（0x00FF05）、按 ADI 参考配置 PLL1/PLL2/输出、VCO 校准 | PLL2 锁定、VCXO 正常；PLL1 无参考时只给 WARN |
| 5 AD9528 输出 | FPGA 测 GBTCLK1（GTX 参考时钟）和 SYSREF 频率 | 245.76 MHz / 960 kHz，误差 ≤ 100 ppm |
| 6 SYSREF_REQUEST | AD9528 设为引脚触发 4 脉冲，FPGA 拉 SYSREF_REQ，数 SYSREF 边沿 | 正好 4 个 |
| 7 AD9378 SPI | 复位、配置 4 线 SPI，按 Talise API 的 `TALISE_verifySpiReadWrite` 读厂商 ID、读写 scratch（低/高地址区），读产品 ID 与硅版本 | 全部一致；产品 ID 3 = AD9378-2（Tx/ORx） |
| 8 AD9378 GPIO | GPIO_0..18 走查：AD9378 发、FPGA 收，再反过来（Talise SPI bit-bang 模式），走 1、走 0、全 0/1、交替 | 两个方向全部一致 |
| 9 控制线电平 | RESETB、TEST、TX/RX_ENABLE、GP_INTERRUPT、JESD SYNCOUTB/SYNCINB 当前电平 | 仅显示；TEST 读到高电平判 FAIL |

LED：LED0 闪烁 = 固件在跑；LED1 = AD9528 PLL2 锁定；LED2 = AD9378 SPI 正常；LED3 = 参考时钟频率正确；
LED4 = SYSREF 正确；LED5 = 自检全部通过；LED6 = FPGA 已加载（硬件分频 200 MHz 闪烁）；
LED7 = GBTCLK1 有时钟（硬件分频参考时钟闪烁，不依赖 MicroBlaze）。

板载 16x2 LCD 显示简要状态，空闲时每 0.5 s 重新读一次 AD9528 锁定状态：

```
9528 P1:-- P2:LK     第 1 行：AD9528 PLL1/PLL2，LK = 锁定，-- = 未锁；SPI 不通时显示 9528 SPI FAIL
9378 OK   F0 W1      第 2 行：AD9378 SPI 校验 OK/FAIL，以及自检失败数 F、警告数 W
```

LCD 内容同时镜像到串口：每次自检结束打印一次，空闲时内容一变就再打印；`lcd` 命令随时显示，
打印的是从 FPGA 里读回的字符，和面板上一致：

```
  LCD +----------------+
      |9528 P1:-- P2:LK|
      |9378 OK   F0 W1 |
      +----------------+
```

上电后、固件运行前，LCD 显示 `KC705 bring-up`（由 FPGA 自己写，能看到这行就说明比特流已加载）。
LCD 驱动核心是 `fpga/rtl/common/lcd1602.v`，输入是 32 个字符的总线，主设计可以直接用硬件状态
（例如 JESD 链路状态）驱动它，不需要处理器。

## 构建（本地，Vivado 2023.2）

```bash
cd fpga/bringup
vivado -mode batch -source scripts/build.tcl                    # 默认 8 线程，约 10~15 分钟；-tclargs -jobs N 可改
source <Vitis 安装目录>/settings64.sh                           # 需要 XILINX_VITIS 和 mb-gcc
xsct scripts/vitis.tcl                                          # 编译 MicroBlaze 固件
```

Vitis 2023.2 的 embedded 安装没有旧版工作区（`setws`/`platform`/`app` 会报
`--classic option is not supported`），所以 `vitis.tcl` 直接用 HSI 生成 BSP，再用 mb-gcc 编译
`sw/src`。中间 `generate_app` 的链接失败（还没有 main）和 `xparameters.h` 里 DLMB/ILMB 重定义警告都是正常的。
已在 Vivado 2023.2 上实测：时序满足（WNS +0.98 ns），约 3.9k LUT、32 个 BRAM，固件代码段约 61 KB。

产物都在 `fpga/bringup/build/`（已被 .gitignore 忽略）：`kc705_bringup.bit`、`kc705_bringup.xsa`、
`bringup.elf`，以及 `timing.rpt`、`utilization.rpt`。

## 上板运行

1. KC705 接好子卡、电源和 USB-JTAG、USB-UART 两根线。确认 VADJ = 2.5 V。
2. 打开串口终端：CP2103 对应的串口，115200 8N1（Linux 一般是 `/dev/ttyUSB0`，`screen /dev/ttyUSB0 115200`）。
3. 下载比特流和固件并运行：

   ```bash
   cd fpga/bringup
   xsct scripts/run.tcl
   ```

4. 终端里会看到自检输出，最后一行是 `===== N passed, M failed, K warnings: PASS/FAIL =====`。
   输入 `help` 看命令，输入 `all v` 重跑并附带 I2C 扫描和 EEPROM 内容。

想让板子脱离 JTAG 自己启动，可以把固件合进比特流：`scripts/merge_elf.sh`，生成
`build/kc705_bringup_with_fw.bit`，再用 Vivado Hardware Manager 下载或烧进 KC705 的 BPI Flash。

## 控制台命令

```
all [v]               完整自检（v = 详细：I2C 扫描、EEPROM 十六进制）
info                  比特流时间、运行时间、拨码开关
freq [n]              测量全部时钟输入 n 次（按任意键停止）
gate <ms>             频率计闸门时间（默认 1000 ms，1 Hz 分辨率）
clk [MHz] [sysrefkHz] 复位并配置 AD9528，例如 clk 122.88 480
clkstat               AD9528 锁定状态
sysref cont|pulse [n] 连续 SYSREF，或用 SYSREF_REQ 引脚触发 n 个脉冲（1/2/4/6/8）
adrv                  复位 AD9378 并做 SPI 校验
gpiotest              AD9378 GPIO_0..18 走线测试
r adrv|clk <addr>     读 SPI 寄存器，例如 r adrv 0x4
w adrv|clk <addr> <v> 写 SPI 寄存器
dump adrv|clk <a> <n> 连续读 n 个寄存器
pins                  显示控制线和 JESD SYNC 电平
pin <bit> 0|1|z       单独驱动或释放 gpio_fmc 的某一位（位定义见 rtl/system_top.v）
sync 0|1              驱动 JESD SYNCINB0/1
i2c / fru / si5324    I2C 扫描 / 读子卡 FRU / Si5324 状态
lcd [init]            在串口显示 LCD 内容；init = 重新初始化 LCD（插拔后用）
```

频率计通道：0 GBTCLK1（AD9528 FPGA_REF_CLK）、1 GBTCLK0、2 FMC SYSREF、3 Si5324、4 Si570、
5 SMA_MGT_REFCLK、6 USER_SMA_CLOCK、7 200 MHz 系统时钟。可以把信号源接到 SMA 口验证计数器。

## 故障排查

| 现象 | 先查 |
|---|---|
| 终端无输出，LED6 不闪 | 比特流没加载；JTAG 线、`run.tcl` 输出 |
| LED6 闪但无输出 | 串口号、波特率；`run.tcl` 是否下载了 elf |
| AD9528 ID 读到 0x00 或 0xFF | 子卡供电、VADJ、SPI 线（FMC H13/H14/G12）、CS1（D15）、AD9528 RESETB（D26） |
| PLL2 不锁 / VCXO missing | 子卡 VCXO、AD9528 供电；用 `clkstat` 看状态位 |
| GBTCLK1 无时钟但 PLL2 锁定 | OUT1 到 FMC B20/B21 的走线、AC 耦合电容；LED7 是否闪 |
| SYSREF 频率对但脉冲数为 0 | SYSREF_REQUEST 线（FMC D27） |
| AD9378 读回全 0xFF | RESETB（H10）、CS0（D14）、子卡供电；`pin 20 0` / `pin 20 1` 手动复位后 `r adrv 0xc` |
| 厂商 ID 对、scratch 写不进 | MOSI（H14）或 SPI 时序；`gate`/`clk` 正常说明 SCK 通 |
| 产品 ID 不是 3 | 卡上可能是 ADRV9009 或 AD9378-1，确认器件型号 |
| GPIO 测试全部位都不对 | Talise 的 GPIO bit-bang 可能需要器件时钟或完整初始化，单看这一项不代表走线坏；个别位不对才说明走线问题 |

## 离线验证（不需要 Vivado 和板子）

```bash
fpga/bringup/sim/run_sim.sh              # 频率计和 LCD 驱动 RTL 仿真（Icarus Verilog）
make -C fpga/bringup/sw/test             # 固件在主机上跑，对接软件板卡模型
```

主机测试会检查 AD9528 的寄存器配置值（按 ADI no-OS 推算），以及正常板卡、无 FRU、AD9378 或 AD9528 SPI 不通、
GPIO_7 短路、SYSREF_REQ 断开这几种情况下自检的判断是否正确。

## 已知限制与下一步

- 这些 Tcl 脚本还没在 Vivado 里实际跑过（云端没有 Vivado）。第一次构建如果报错，把 `vivado.log` 发给我，我来修。
- 不测 GTX 链路本身。参考时钟测通以后，下一步建议用 Vivado 自带的 IBERT 7 Series GTX 例程，
  对 Quad 118（FMC DP0..3）在 9.8304 Gb/s、参考时钟 245.76 MHz（MGTREFCLK1）下跑 PRBS31，
  验证 4 收 4 发的信号完整性。对端是 AD9378，需要它先完成初始化，再打开 ORx framer 的 PRBS 发生器和
  Tx deframer 的 PRBS 校验，所以这一步放在完整设计的阶段 0 里做。
- Si5324 只读器件号和状态，不配置 156.25 MHz 输出；万兆口的时钟留给完整设计。
- 寄存器表见 `docs/regmap_bringup.yaml`，与主设计的 `docs/regmap/regmap.yaml` 相互独立。

## 目录

```
rtl/system_top.v               顶层：I/O 缓冲、频率计、心跳 LED
rtl/bringup_freq_counter.v     8 通道频率/边沿计数器（AXI-Lite）
rtl/axi_lcd1602.v              16x2 LCD 的 AXI-Lite 文本缓冲（核心在 ../rtl/common/lcd1602.v）
constr/kc705_bringup.xdc       KC705 板载引脚与时序
constr/fmc_ad9378.xdc          FMC HPC 子卡引脚（换卡只改这里）
scripts/build.tcl, bd.tcl      Vivado 工程与 block design
scripts/vitis.tcl, run.tcl     XSCT：编译固件（HSI + mb-gcc）、下载运行
scripts/merge_elf.sh           固件合入比特流
sw/src/                        MicroBlaze 固件
sw/test/                       固件主机测试与板卡模型
sim/                           频率计仿真
docs/regmap_bringup.yaml       自定义模块寄存器表
```
