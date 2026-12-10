// KC705 + AD9378 hardware bring-up image: top level.
//
// The block design "system" (scripts/bd.tcl) holds MicroBlaze, UART, SPI, GPIO and I2C. This file
// adds the I/O buffers, the clock frequency counter and two hardware heartbeat LEDs:
//   LED6 blinks (~0.75 Hz) from the 200 MHz system clock -> bitstream loaded, FPGA running
//   LED7 blinks (~0.9 Hz at 245.76 MHz) from the FMC GBTCLK1 reference -> AD9528 clock reaches FPGA
//
// fmc_ctrl GPIO bit order (AXI GPIO "gpio_fmc", 28 bits):
//   [18:0] AD9378 GPIO_0..18      (input by default)
//   [19]   AD9378 GP_INTERRUPT    (input)
//   [20]   AD9378 RESETB          (output, default 0 = in reset)
//   [21]   AD9378 TEST            (output, default 0, keep 0)
//   [22]   TX1_ENABLE  [23] TX2_ENABLE  [24] RX1_ENABLE  [25] RX2_ENABLE   (outputs, default 0)
//   [26]   AD9528 SYSREF_REQUEST  (output, default 0)
//   [27]   AD9528 RESETB          (output, default 0 = in reset)
//
// Frequency counter channels (see sw/src/hw.h):
//   0 FMC GBTCLK1 (AD9528 OUT1 FPGA_REF_CLK)   4 Si570 USER_CLOCK
//   1 FMC GBTCLK0                               5 SMA_MGT_REFCLK
//   2 FMC SYSREF  (AD9528 OUT3 FPGA_SYSREF)     6 USER_SMA_CLOCK
//   3 Si5324 output                              7 200 MHz system clock (counter self-check)
`timescale 1ns / 1ps
`default_nettype none

module system_top (
  input  wire        sys_clk_p,
  input  wire        sys_clk_n,
  input  wire        sys_rst,

  input  wire        uart_rxd,
  output wire        uart_txd,

  inout  wire        iic_scl,
  inout  wire        iic_sda,
  output wire        iic_mux_rst_n,

  output wire [7:0]  led,
  output wire [3:0]  lcd_db,
  output wire        lcd_e,
  output wire        lcd_rs,
  output wire        lcd_rw,
  input  wire [3:0]  dip_sw,
  input  wire [4:0]  btn,

  output wire        si5324_rst_n,
  input  wire        si5324_int,
  input  wire        si5324_clk_p,
  input  wire        si5324_clk_n,
  input  wire        si570_clk_p,
  input  wire        si570_clk_n,
  input  wire        sma_mgt_refclk_p,
  input  wire        sma_mgt_refclk_n,
  input  wire        user_sma_clk_p,
  input  wire        user_sma_clk_n,

  // FMC HPC: AD9378 card
  input  wire        fmc_gbtclk0_p,
  input  wire        fmc_gbtclk0_n,
  input  wire        fmc_gbtclk1_p,
  input  wire        fmc_gbtclk1_n,
  input  wire        sysref_p,
  input  wire        sysref_n,
  output wire        sysref_out_p,
  output wire        sysref_out_n,
  output wire        rx_sync_p,
  output wire        rx_sync_n,
  output wire        rx_os_sync_p,
  output wire        rx_os_sync_n,
  input  wire        tx_sync_p,
  input  wire        tx_sync_n,
  input  wire        tx_sync_1_p,
  input  wire        tx_sync_1_n,

  output wire        spi_csn_ad9378,
  output wire        spi_csn_ad9528,
  output wire        spi_clk,
  output wire        spi_mosi,
  input  wire        spi_miso,

  inout  wire [18:0] ad9378_gpio,
  inout  wire        ad9378_gpint,
  inout  wire        ad9378_reset_b,
  inout  wire        ad9378_test,
  inout  wire        ad9378_tx1_enable,
  inout  wire        ad9378_tx2_enable,
  inout  wire        ad9378_rx1_enable,
  inout  wire        ad9378_rx2_enable,
  inout  wire        ad9528_sysref_req,
  inout  wire        ad9528_reset_b
);

  // ---------------------------------------------------------------- clocks
  wire sys_clk_ibuf, sys_clk_200;
  IBUFDS i_ibufds_sys (.I(sys_clk_p), .IB(sys_clk_n), .O(sys_clk_ibuf));
  BUFG   i_bufg_sys   (.I(sys_clk_ibuf), .O(sys_clk_200));

  wire gbtclk0, gbtclk1, si5324_clk, sma_mgt_clk;
  wire gbtclk0_g, gbtclk1_g, si5324_clk_g, sma_mgt_clk_g;
  IBUFDS_GTE2 i_ibufds_gbt0   (.CEB(1'b0), .I(fmc_gbtclk0_p),    .IB(fmc_gbtclk0_n),    .O(gbtclk0),     .ODIV2());
  IBUFDS_GTE2 i_ibufds_gbt1   (.CEB(1'b0), .I(fmc_gbtclk1_p),    .IB(fmc_gbtclk1_n),    .O(gbtclk1),     .ODIV2());
  IBUFDS_GTE2 i_ibufds_si5324 (.CEB(1'b0), .I(si5324_clk_p),     .IB(si5324_clk_n),     .O(si5324_clk),  .ODIV2());
  IBUFDS_GTE2 i_ibufds_smamgt (.CEB(1'b0), .I(sma_mgt_refclk_p), .IB(sma_mgt_refclk_n), .O(sma_mgt_clk), .ODIV2());
  BUFG i_bufg_gbt0   (.I(gbtclk0),     .O(gbtclk0_g));
  BUFG i_bufg_gbt1   (.I(gbtclk1),     .O(gbtclk1_g));
  BUFG i_bufg_si5324 (.I(si5324_clk),  .O(si5324_clk_g));
  BUFG i_bufg_smamgt (.I(sma_mgt_clk), .O(sma_mgt_clk_g));

  wire si570_clk, si570_clk_g, user_sma_clk, user_sma_clk_g, sysref, sysref_g;
  IBUFDS i_ibufds_si570    (.I(si570_clk_p),    .IB(si570_clk_n),    .O(si570_clk));
  IBUFDS i_ibufds_user_sma (.I(user_sma_clk_p), .IB(user_sma_clk_n), .O(user_sma_clk));
  IBUFDS i_ibufds_sysref   (.I(sysref_p),       .IB(sysref_n),       .O(sysref));
  BUFG i_bufg_si570    (.I(si570_clk),    .O(si570_clk_g));
  BUFG i_bufg_user_sma (.I(user_sma_clk), .O(user_sma_clk_g));
  BUFG i_bufg_sysref   (.I(sysref),       .O(sysref_g));

  // ---------------------------------------------------------------- JESD sync lines (static here)
  wire [7:0] gpio_misc_o;
  wire [7:0] gpio_misc_i;
  wire tx_sync, tx_sync_1;
  OBUFDS i_obufds_rx_sync    (.I(gpio_misc_o[0]), .O(rx_sync_p),    .OB(rx_sync_n));
  OBUFDS i_obufds_rx_os_sync (.I(gpio_misc_o[1]), .O(rx_os_sync_p), .OB(rx_os_sync_n));
  OBUFDS i_obufds_sysref_out (.I(gpio_misc_o[2]), .O(sysref_out_p), .OB(sysref_out_n));
  IBUFDS i_ibufds_tx_sync    (.I(tx_sync_p),   .IB(tx_sync_n),   .O(tx_sync));
  IBUFDS i_ibufds_tx_sync_1  (.I(tx_sync_1_p), .IB(tx_sync_1_n), .O(tx_sync_1));
  assign si5324_rst_n  = gpio_misc_o[3];
  assign iic_mux_rst_n = gpio_misc_o[4];
  assign gpio_misc_i   = {5'd0, si5324_int, tx_sync_1, tx_sync};

  // ---------------------------------------------------------------- FMC control GPIO
  wire [27:0] fmc_i, fmc_o, fmc_t;
  genvar g;
  generate
    for (g = 0; g < 19; g = g + 1) begin : g_gpio_iobuf
      IOBUF i_iobuf (.I(fmc_o[g]), .T(fmc_t[g]), .O(fmc_i[g]), .IO(ad9378_gpio[g]));
    end
  endgenerate
  IOBUF i_iobuf_gpint  (.I(fmc_o[19]), .T(fmc_t[19]), .O(fmc_i[19]), .IO(ad9378_gpint));
  IOBUF i_iobuf_resetb (.I(fmc_o[20]), .T(fmc_t[20]), .O(fmc_i[20]), .IO(ad9378_reset_b));
  IOBUF i_iobuf_test   (.I(fmc_o[21]), .T(fmc_t[21]), .O(fmc_i[21]), .IO(ad9378_test));
  IOBUF i_iobuf_tx1en  (.I(fmc_o[22]), .T(fmc_t[22]), .O(fmc_i[22]), .IO(ad9378_tx1_enable));
  IOBUF i_iobuf_tx2en  (.I(fmc_o[23]), .T(fmc_t[23]), .O(fmc_i[23]), .IO(ad9378_tx2_enable));
  IOBUF i_iobuf_rx1en  (.I(fmc_o[24]), .T(fmc_t[24]), .O(fmc_i[24]), .IO(ad9378_rx1_enable));
  IOBUF i_iobuf_rx2en  (.I(fmc_o[25]), .T(fmc_t[25]), .O(fmc_i[25]), .IO(ad9378_rx2_enable));
  IOBUF i_iobuf_srreq  (.I(fmc_o[26]), .T(fmc_t[26]), .O(fmc_i[26]), .IO(ad9528_sysref_req));
  IOBUF i_iobuf_clkrst (.I(fmc_o[27]), .T(fmc_t[27]), .O(fmc_i[27]), .IO(ad9528_reset_b));

  // ---------------------------------------------------------------- block design
  wire        cpu_clk, cpu_resetn;
  wire [1:0]  spi_csn;
  wire [5:0]  gpio_led;
  wire [11:0] fc_awaddr, fc_araddr;
  wire [31:0] fc_awaddr32, fc_araddr32, fc_wdata, fc_rdata;
  wire [3:0]  fc_wstrb;
  wire [31:0] lcd_awaddr32, lcd_araddr32, lcd_wdata, lcd_rdata;
  wire [3:0]  lcd_wstrb;
  wire [1:0]  lcd_bresp, lcd_rresp;
  wire        lcd_awvalid, lcd_awready, lcd_wvalid, lcd_wready, lcd_bvalid, lcd_bready;
  wire        lcd_arvalid, lcd_arready, lcd_rvalid, lcd_rready;
  wire [1:0]  fc_bresp, fc_rresp;
  wire        fc_awvalid, fc_awready, fc_wvalid, fc_wready, fc_bvalid, fc_bready;
  wire        fc_arvalid, fc_arready, fc_rvalid, fc_rready;

  system_wrapper i_system (
    .sys_clk_200   (sys_clk_200),
    .sys_rst       (sys_rst),
    .cpu_clk       (cpu_clk),
    .cpu_resetn    (cpu_resetn),
    .uart_rxd      (uart_rxd),
    .uart_txd      (uart_txd),
    .iic_scl_io    (iic_scl),
    .iic_sda_io    (iic_sda),
    .spi_sck       (spi_clk),
    .spi_mosi      (spi_mosi),
    .spi_miso      (spi_miso),
    .spi_csn       (spi_csn),
    .gpio_fmc_i    (fmc_i),
    .gpio_fmc_o    (fmc_o),
    .gpio_fmc_t    (fmc_t),
    .gpio_misc_o   (gpio_misc_o),
    .gpio_misc_i   (gpio_misc_i),
    .gpio_led      (gpio_led),
    .gpio_sw       ({btn, dip_sw}),
    .M_AXI_FC_awaddr  (fc_awaddr32),
    .M_AXI_FC_awprot  (),
    .M_AXI_FC_awvalid (fc_awvalid),
    .M_AXI_FC_awready (fc_awready),
    .M_AXI_FC_wdata   (fc_wdata),
    .M_AXI_FC_wstrb   (fc_wstrb),
    .M_AXI_FC_wvalid  (fc_wvalid),
    .M_AXI_FC_wready  (fc_wready),
    .M_AXI_FC_bresp   (fc_bresp),
    .M_AXI_FC_bvalid  (fc_bvalid),
    .M_AXI_FC_bready  (fc_bready),
    .M_AXI_FC_araddr  (fc_araddr32),
    .M_AXI_FC_arprot  (),
    .M_AXI_FC_arvalid (fc_arvalid),
    .M_AXI_FC_arready (fc_arready),
    .M_AXI_FC_rdata   (fc_rdata),
    .M_AXI_FC_rresp   (fc_rresp),
    .M_AXI_FC_rvalid  (fc_rvalid),
    .M_AXI_FC_rready  (fc_rready),
    .M_AXI_LCD_awaddr  (lcd_awaddr32),
    .M_AXI_LCD_awprot  (),
    .M_AXI_LCD_awvalid (lcd_awvalid),
    .M_AXI_LCD_awready (lcd_awready),
    .M_AXI_LCD_wdata   (lcd_wdata),
    .M_AXI_LCD_wstrb   (lcd_wstrb),
    .M_AXI_LCD_wvalid  (lcd_wvalid),
    .M_AXI_LCD_wready  (lcd_wready),
    .M_AXI_LCD_bresp   (lcd_bresp),
    .M_AXI_LCD_bvalid  (lcd_bvalid),
    .M_AXI_LCD_bready  (lcd_bready),
    .M_AXI_LCD_araddr  (lcd_araddr32),
    .M_AXI_LCD_arprot  (),
    .M_AXI_LCD_arvalid (lcd_arvalid),
    .M_AXI_LCD_arready (lcd_arready),
    .M_AXI_LCD_rdata   (lcd_rdata),
    .M_AXI_LCD_rresp   (lcd_rresp),
    .M_AXI_LCD_rvalid  (lcd_rvalid),
    .M_AXI_LCD_rready  (lcd_rready)
  );
  assign spi_csn_ad9378 = spi_csn[0];
  assign spi_csn_ad9528 = spi_csn[1];
  assign fc_awaddr = fc_awaddr32[11:0];
  assign fc_araddr = fc_araddr32[11:0];

  // ---------------------------------------------------------------- frequency counter
  wire [31:0] usr_access;
  USR_ACCESSE2 i_usr_access (.CFGCLK(), .DATA(usr_access), .DATAVALID());

  bringup_freq_counter #(.NUM_CH(8), .REF_HZ(100000000)) i_fc (
    .s_axi_aclk    (cpu_clk),
    .s_axi_aresetn (cpu_resetn),
    .s_axi_awaddr  (fc_awaddr),
    .s_axi_awvalid (fc_awvalid),
    .s_axi_awready (fc_awready),
    .s_axi_wdata   (fc_wdata),
    .s_axi_wstrb   (fc_wstrb),
    .s_axi_wvalid  (fc_wvalid),
    .s_axi_wready  (fc_wready),
    .s_axi_bresp   (fc_bresp),
    .s_axi_bvalid  (fc_bvalid),
    .s_axi_bready  (fc_bready),
    .s_axi_araddr  (fc_araddr),
    .s_axi_arvalid (fc_arvalid),
    .s_axi_arready (fc_arready),
    .s_axi_rdata   (fc_rdata),
    .s_axi_rresp   (fc_rresp),
    .s_axi_rvalid  (fc_rvalid),
    .s_axi_rready  (fc_rready),
    .build_time    (usr_access),
    .meas_clk      ({sys_clk_200, user_sma_clk_g, sma_mgt_clk_g, si570_clk_g,
                     si5324_clk_g, sysref_g, gbtclk0_g, gbtclk1_g})
  );

  // ---------------------------------------------------------------- 16x2 LCD (firmware status)
  axi_lcd1602 #(.CLK_HZ(100000000)) i_lcd (
    .s_axi_aclk    (cpu_clk),
    .s_axi_aresetn (cpu_resetn),
    .s_axi_awaddr  (lcd_awaddr32[11:0]),
    .s_axi_awvalid (lcd_awvalid),
    .s_axi_awready (lcd_awready),
    .s_axi_wdata   (lcd_wdata),
    .s_axi_wstrb   (lcd_wstrb),
    .s_axi_wvalid  (lcd_wvalid),
    .s_axi_wready  (lcd_wready),
    .s_axi_bresp   (lcd_bresp),
    .s_axi_bvalid  (lcd_bvalid),
    .s_axi_bready  (lcd_bready),
    .s_axi_araddr  (lcd_araddr32[11:0]),
    .s_axi_arvalid (lcd_arvalid),
    .s_axi_arready (lcd_arready),
    .s_axi_rdata   (lcd_rdata),
    .s_axi_rresp   (lcd_rresp),
    .s_axi_rvalid  (lcd_rvalid),
    .s_axi_rready  (lcd_rready),
    .lcd_db        (lcd_db),
    .lcd_e         (lcd_e),
    .lcd_rs        (lcd_rs),
    .lcd_rw        (lcd_rw)
  );

  // ---------------------------------------------------------------- LEDs
  reg [27:0] hb_sys = 28'd0;
  reg [27:0] hb_ref = 28'd0;
  always @(posedge sys_clk_200) hb_sys <= hb_sys + 28'd1;
  always @(posedge gbtclk1_g)   hb_ref <= hb_ref + 28'd1;
  assign led = {hb_ref[27], hb_sys[27], gpio_led};

endmodule

`default_nettype wire
