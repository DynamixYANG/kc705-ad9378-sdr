// KC705 + AD9378-2 customer card (AD9378-2CE01B) on FMC HPC, PCIe Gen2 x8, SFP+ 10GbE.
// FMC pinout from the card schematic, see fpga/scripts/gen_fmc_xdc.py.
//
// GPIO map (axi_gpio, gpio_o / gpio_i bit -> pin), same numbering as ADI's ADRV9009 designs:
//   60 ORx input used by the TDD controller: 0 = ORX1_ENABLE pin, 1 = ORX2_ENABLE pin
//   59 ad9528_reset_b     58 ad9528_sysref_req
//   57 tx1_enable (OR TDD tx_en)    56 tx2_enable (OR TDD tx_en)
//   55 orx1_enable (card net RX1_ENABLE, AD9378-2 ball M5; OR TDD orx_en when bit 60 = 0)
//   54 orx2_enable (card net RX2_ENABLE, ball M7; OR TDD orx_en when bit 60 = 1)
//      The AD9378-2 has one ORx path: never raise both. Talise pin mode TAL_ORX_USES_RX_PINS.
//   53 test   52 reset_b   51 gpint (in)   50..32 AD9378 GPIO_00..18 (see i_iobuf order)
//   16..0  KC705 DIP switches (3..0), buttons N E S W C (8..4), LEDs 0..7 (16..9) (ADI kc705 base).
//          The LEDs and the LCD are driven by dp_core's front panel (PANEL block) unless PANEL.CTRL
//          hands them back to these GPIOs / axi_gpio_lcd; the centre button (bit 8) also clears
//          the panel's latched errors.
// SPI chip selects (axi_spi ss): 0 = AD9378, 1 = AD9528.
`timescale 1ns/100ps
module system_top (
  // ---- KC705 base (ADI projects/common/kc705)
  input           sys_rst,
  input           sys_clk_p,
  input           sys_clk_n,
  input           uart_sin,
  output          uart_sout,
  output  [ 2:0]  ddr3_1_n,
  output  [ 1:0]  ddr3_1_p,
  output          ddr3_reset_n,
  output  [13:0]  ddr3_addr,
  output  [ 2:0]  ddr3_ba,
  output          ddr3_cas_n,
  output          ddr3_ras_n,
  output          ddr3_we_n,
  output          ddr3_ck_n,
  output          ddr3_ck_p,
  output          ddr3_cke,
  output          ddr3_cs_n,
  output  [ 7:0]  ddr3_dm,
  inout   [63:0]  ddr3_dq,
  inout   [ 7:0]  ddr3_dqs_n,
  inout   [ 7:0]  ddr3_dqs_p,
  output          ddr3_odt,
  output          mdio_mdc,
  inout           mdio_mdio,
  output          mii_rst_n,
  input           mii_col,
  input           mii_crs,
  input           mii_rx_clk,
  input           mii_rx_er,
  input           mii_rx_dv,
  input   [ 3:0]  mii_rxd,
  input           mii_tx_clk,
  output          mii_tx_en,
  output  [ 3:0]  mii_txd,
  output  [26:1]  linear_flash_addr,
  output          linear_flash_adv_ldn,
  output          linear_flash_ce_n,
  inout   [15:0]  linear_flash_dq_io,
  output          linear_flash_oen,
  output          linear_flash_wen,
  output          fan_pwm,
  inout   [ 6:0]  gpio_lcd,
  inout   [16:0]  gpio_bd,
  output          iic_rstn,
  inout           iic_scl,
  inout           iic_sda,

  // ---- FMC HPC: AD9378 card
  input           ref_clk1_p,
  input           ref_clk1_n,
  input   [ 1:0]  rx_data_p,      // ORx link L=2: SERDOUT0, SERDOUT1
  input   [ 1:0]  rx_data_n,
  output  [ 3:0]  tx_data_p,
  output  [ 3:0]  tx_data_n,
  output          rx_os_sync_p,
  output          rx_os_sync_n,
  input           tx_sync_p,
  input           tx_sync_n,
  input           sysref_p,
  input           sysref_n,
  output          sysref_out_p,
  output          sysref_out_n,
  output          spi_csn_ad9528,
  output          spi_csn_ad9378,
  output          spi_clk,
  output          spi_mosi,
  input           spi_miso,
  inout           ad9528_reset_b,
  inout           ad9528_sysref_req,
  output          ad9378_tx1_enable,
  output          ad9378_tx2_enable,
  output          ad9378_rx1_enable,
  output          ad9378_rx2_enable,
  inout           ad9378_test,
  inout           ad9378_reset_b,
  inout           ad9378_gpint,
  inout           ad9378_gpio_00,
  inout           ad9378_gpio_01,
  inout           ad9378_gpio_02,
  inout           ad9378_gpio_03,
  inout           ad9378_gpio_04,
  inout           ad9378_gpio_05,
  inout           ad9378_gpio_06,
  inout           ad9378_gpio_07,
  inout           ad9378_gpio_08,
  inout           ad9378_gpio_09,
  inout           ad9378_gpio_10,
  inout           ad9378_gpio_11,
  inout           ad9378_gpio_12,
  inout           ad9378_gpio_13,
  inout           ad9378_gpio_14,
  inout           ad9378_gpio_15,
  inout           ad9378_gpio_16,
  inout           ad9378_gpio_17,
  inout           ad9378_gpio_18,

  // ---- PCIe edge connector (Gen2 x8)
  input           pcie_refclk_p,
  input           pcie_refclk_n,
  input           pcie_perst_n,
  output  [ 7:0]  pcie_txp,
  output  [ 7:0]  pcie_txn,
  input   [ 7:0]  pcie_rxp,
  input   [ 7:0]  pcie_rxn,

  // ---- SFP+ cage (10GBASE-R), Si5324 reference
  input           sfp_refclk_p,
  input           sfp_refclk_n,
  output          sfp_txp,
  output          sfp_txn,
  input           sfp_rxp,
  input           sfp_rxn,
  input           sfp_los,
  output          sfp_tx_disable,
  output          si5324_rst_n,

  // ---- timing I/O on the USER_SMA_GPIO connectors
  input           pps_in,
  output          pa_ctrl
);

  wire    [63:0]  gpio_i;
  wire    [63:0]  gpio_o;
  wire    [63:0]  gpio_t;
  wire    [ 7:0]  spi_csn;
  wire            spi_mosi_s;
  wire            spi_clk_s;
  wire            ref_clk1;
  wire            ref_clk1_bufg;
  wire            pcie_ref_clk;
  wire            rx_os_sync;
  wire            tx_sync;
  wire            sysref;
  wire    [ 3:0]  tdd_pins;      // {lna, pa, orx_en, tx_en}
  wire    [ 7:0]  panel_led;
  wire    [ 6:0]  panel_lcd;
  wire            panel_led_fw;
  wire            panel_lcd_fw;
  wire    [ 6:0]  gpio_lcd_i;
  wire    [ 6:0]  gpio_lcd_o;
  wire    [ 6:0]  gpio_lcd_t;

  assign ddr3_1_p = 2'b11;
  assign ddr3_1_n = 3'b000;
  assign fan_pwm  = 1'b1;
  assign iic_rstn = 1'b1;
  assign si5324_rst_n = 1'b1;     // programmed over I2C by the firmware (156.25 MHz for the SFP)

  assign gpio_i[63:60] = gpio_o[63:60];
  assign gpio_i[57:54] = gpio_o[57:54];
  assign gpio_i[31:17] = gpio_o[31:17];

  // radio enables: firmware GPIO, or the TDD controller when it is enabled
  assign ad9378_tx1_enable = gpio_o[57] | tdd_pins[0];
  assign ad9378_tx2_enable = gpio_o[56] | tdd_pins[0];
  assign ad9378_rx1_enable = gpio_o[55] | (tdd_pins[1] & ~gpio_o[60]);
  assign ad9378_rx2_enable = gpio_o[54] | (tdd_pins[1] &  gpio_o[60]);
  assign pa_ctrl             = tdd_pins[2];

  // ---- clocks and JESD control signals
  IBUFDS_GTE2 i_ibufds_ref_clk1 (.CEB(1'b0), .I(ref_clk1_p), .IB(ref_clk1_n), .O(ref_clk1), .ODIV2());
  BUFG i_bufg_ref_clk (.I(ref_clk1), .O(ref_clk1_bufg));
  IBUFDS_GTE2 i_ibufds_pcie_ref (.CEB(1'b0), .I(pcie_refclk_p), .IB(pcie_refclk_n), .O(pcie_ref_clk), .ODIV2());

  OBUFDS i_obufds_rx_os_sync (.I(rx_os_sync), .O(rx_os_sync_p), .OB(rx_os_sync_n));
  OBUFDS i_obufds_sysref_out (.I(1'b0), .O(sysref_out_p), .OB(sysref_out_n));
  IBUFDS i_ibufds_tx_sync (.I(tx_sync_p), .IB(tx_sync_n), .O(tx_sync));
  IBUFDS i_ibufds_sysref (.I(sysref_p), .IB(sysref_n), .O(sysref));

  // ---- card control pins
  ad_iobuf #(.DATA_WIDTH(24)) i_iobuf (
    .dio_t ({gpio_t[59:58], gpio_t[53:32]}),
    .dio_i ({gpio_o[59:58], gpio_o[53:32]}),
    .dio_o ({gpio_i[59:58], gpio_i[53:32]}),
    .dio_p ({ad9528_reset_b,       // 59
             ad9528_sysref_req,    // 58
             ad9378_test,        // 53
             ad9378_reset_b,     // 52
             ad9378_gpint,       // 51
             ad9378_gpio_00,     // 50
             ad9378_gpio_01,     // 49
             ad9378_gpio_02,     // 48
             ad9378_gpio_03,     // 47
             ad9378_gpio_04,     // 46
             ad9378_gpio_05,     // 45
             ad9378_gpio_06,     // 44
             ad9378_gpio_07,     // 43
             ad9378_gpio_15,     // 42
             ad9378_gpio_08,     // 41
             ad9378_gpio_09,     // 40
             ad9378_gpio_10,     // 39
             ad9378_gpio_11,     // 38
             ad9378_gpio_12,     // 37
             ad9378_gpio_14,     // 36
             ad9378_gpio_13,     // 35
             ad9378_gpio_17,     // 34
             ad9378_gpio_16,     // 33
             ad9378_gpio_18}));  // 32

  ad_iobuf #(.DATA_WIDTH(17)) i_iobuf_bd (
    .dio_t ({panel_led_fw ? gpio_t[16:9] : 8'h00,      gpio_t[8:0]}),
    .dio_i ({panel_led_fw ? gpio_o[16:9] : panel_led,  gpio_o[8:0]}),
    .dio_o (gpio_i[16:0]),
    .dio_p (gpio_bd));

  // LCD: {E, RS, RW, DB7..DB4}; the panel drives it unless PANEL.CTRL.LCD_FW
  ad_iobuf #(.DATA_WIDTH(7)) i_iobuf_lcd (
    .dio_t (panel_lcd_fw ? gpio_lcd_t : 7'h00),
    .dio_i (panel_lcd_fw ? gpio_lcd_o : panel_lcd),
    .dio_o (gpio_lcd_i),
    .dio_p (gpio_lcd));

  assign spi_csn_ad9378 = spi_csn[0];
  assign spi_csn_ad9528   = spi_csn[1];
  assign spi_clk          = spi_clk_s;
  assign spi_mosi         = spi_mosi_s;

  system_wrapper i_system_wrapper (
    .ddr3_addr (ddr3_addr),
    .ddr3_ba (ddr3_ba),
    .ddr3_cas_n (ddr3_cas_n),
    .ddr3_ck_n (ddr3_ck_n),
    .ddr3_ck_p (ddr3_ck_p),
    .ddr3_cke (ddr3_cke),
    .ddr3_cs_n (ddr3_cs_n),
    .ddr3_dm (ddr3_dm),
    .ddr3_dq (ddr3_dq),
    .ddr3_dqs_n (ddr3_dqs_n),
    .ddr3_dqs_p (ddr3_dqs_p),
    .ddr3_odt (ddr3_odt),
    .ddr3_ras_n (ddr3_ras_n),
    .ddr3_reset_n (ddr3_reset_n),
    .ddr3_we_n (ddr3_we_n),
    .gpio0_i (gpio_i[31:0]),
    .gpio0_o (gpio_o[31:0]),
    .gpio0_t (gpio_t[31:0]),
    .gpio1_i (gpio_i[63:32]),
    .gpio1_o (gpio_o[63:32]),
    .gpio1_t (gpio_t[63:32]),
    .gpio_lcd_i (gpio_lcd_i),
    .gpio_lcd_o (gpio_lcd_o),
    .gpio_lcd_t (gpio_lcd_t),
    .iic_main_scl_io (iic_scl),
    .iic_main_sda_io (iic_sda),
    .linear_flash_addr (linear_flash_addr),
    .linear_flash_adv_ldn (linear_flash_adv_ldn),
    .linear_flash_ce_n (linear_flash_ce_n),
    .linear_flash_dq_io (linear_flash_dq_io),
    .linear_flash_oen (linear_flash_oen),
    .linear_flash_wen (linear_flash_wen),
    .mdio_mdc (mdio_mdc),
    .mdio_mdio_io (mdio_mdio),
    .mii_col (mii_col),
    .mii_crs (mii_crs),
    .mii_rst_n (mii_rst_n),
    .mii_rx_clk (mii_rx_clk),
    .mii_rx_dv (mii_rx_dv),
    .mii_rx_er (mii_rx_er),
    .mii_rxd (mii_rxd),
    .mii_tx_clk (mii_tx_clk),
    .mii_tx_en (mii_tx_en),
    .mii_txd (mii_txd),
    .sys_clk_n (sys_clk_n),
    .sys_clk_p (sys_clk_p),
    .sys_rst (sys_rst),
    .uart_sin (uart_sin),
    .uart_sout (uart_sout),
    .spi_clk_i (spi_clk_s),
    .spi_clk_o (spi_clk_s),
    .spi_csn_i (spi_csn),
    .spi_csn_o (spi_csn),
    .spi_sdi_i (spi_miso),
    .spi_sdo_i (spi_mosi_s),
    .spi_sdo_o (spi_mosi_s),
    // AD9378 JESD
    .ref_clk (ref_clk1_bufg),
    .tx_ref_clk_0 (ref_clk1),
    .rx_ref_clk_0 (ref_clk1),
    .tx_data_0_p (tx_data_p[0]),
    .tx_data_0_n (tx_data_n[0]),
    .tx_data_1_p (tx_data_p[1]),
    .tx_data_1_n (tx_data_n[1]),
    .tx_data_2_p (tx_data_p[2]),
    .tx_data_2_n (tx_data_n[2]),
    .tx_data_3_p (tx_data_p[3]),
    .tx_data_3_n (tx_data_n[3]),
    .rx_data_0_p (rx_data_p[0]),
    .rx_data_0_n (rx_data_n[0]),
    .rx_data_1_p (rx_data_p[1]),
    .rx_data_1_n (rx_data_n[1]),
    .tx_sync_0 (tx_sync),
    .tx_sysref_0 (sysref),
    .rx_sync_0 (rx_os_sync),
    .rx_sysref_0 (sysref),
    // PCIe
    .pcie_ref_clk (pcie_ref_clk),
    .pcie_perst_n (pcie_perst_n),
    .pcie_mgt_txp (pcie_txp),
    .pcie_mgt_txn (pcie_txn),
    .pcie_mgt_rxp (pcie_rxp),
    .pcie_mgt_rxn (pcie_rxn),
    // SFP+
    .sfp_refclk_p (sfp_refclk_p),
    .sfp_refclk_n (sfp_refclk_n),
    .sfp_txp (sfp_txp),
    .sfp_txn (sfp_txn),
    .sfp_rxp (sfp_rxp),
    .sfp_rxn (sfp_rxn),
    .sfp_los (sfp_los),
    .sfp_tx_disable (sfp_tx_disable),
    // timing
    .pps_ext (pps_in),
    .tdd_pins (tdd_pins),
    // front panel
    .jesd_tx_sync (tx_sync),
    .jesd_orx_sync (rx_os_sync),
    .panel_btn (gpio_i[8]),
    .panel_led (panel_led),
    .panel_lcd (panel_lcd),
    .panel_led_fw (panel_led_fw),
    .panel_lcd_fw (panel_lcd_fw));

endmodule
