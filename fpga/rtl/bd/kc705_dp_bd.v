// Block-design wrapper of kc705_dp_core (Vivado module reference).
// Adds the interface/clock attributes IP integrator needs, the device DNA reader, and the
// XDMA tkeep pins. Simulation uses kc705_dp_core directly.
`timescale 1ns/1ps
`default_nettype none
module kc705_dp_bd #(
  parameter [31:0] FPGA_VERSION = 32'h00_01_0000,
  parameter [31:0] GIT_HASH     = 32'h0000_0000,
  parameter [31:0] BUILD_TIME   = 32'h0000_0000,
  parameter [31:0] AXI_WINDOW   = 32'h7C00_0000,
  parameter [31:0] DDR_BASE     = 32'h8400_0000      // burst regions start here on the MicroBlaze DDR map
) (
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 pkt_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF s_axil, ASSOCIATED_RESET pkt_rst, FREQ_HZ 250000000" *)
  input  wire         pkt_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 pkt_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         pkt_rst,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 dev_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_RESET dev_rst" *)
  input  wire         dev_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 dev_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         dev_rst,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 eth_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF m_axil, ASSOCIATED_RESET eth_rst, FREQ_HZ 156250000" *)
  input  wire         eth_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 eth_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         eth_rst,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 pcie_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF s_h2c:m_c2h, ASSOCIATED_RESET pcie_rstn" *)
  input  wire         pcie_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 pcie_rstn RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_LOW" *)
  input  wire         pcie_rstn,             // XDMA axi_aresetn
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 ui_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF m_axi, ASSOCIATED_RESET ui_rst, FREQ_HZ 200000000" *)
  input  wire         ui_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 ui_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         ui_rst,

  input  wire [15:0]  s_axil_awaddr,
  input  wire [2:0]   s_axil_awprot,
  input  wire         s_axil_awvalid,
  output wire         s_axil_awready,
  input  wire [31:0]  s_axil_wdata,
  input  wire [3:0]   s_axil_wstrb,
  input  wire         s_axil_wvalid,
  output wire         s_axil_wready,
  output wire [1:0]   s_axil_bresp,
  output wire         s_axil_bvalid,
  input  wire         s_axil_bready,
  input  wire [15:0]  s_axil_araddr,
  input  wire [2:0]   s_axil_arprot,
  input  wire         s_axil_arvalid,
  output wire         s_axil_arready,
  output wire [31:0]  s_axil_rdata,
  output wire [1:0]   s_axil_rresp,
  output wire         s_axil_rvalid,
  input  wire         s_axil_rready,
  (* X_INTERFACE_INFO = "xilinx.com:signal:interrupt:1.0 mbox_irq INTERRUPT" *)
  (* X_INTERFACE_PARAMETER = "SENSITIVITY EDGE_RISING" *)
  output wire         mbox_irq,

  output wire [31:0]  m_axil_awaddr,
  output wire [2:0]   m_axil_awprot,
  output wire         m_axil_awvalid,
  input  wire         m_axil_awready,
  output wire [31:0]  m_axil_wdata,
  output wire [3:0]   m_axil_wstrb,
  output wire         m_axil_wvalid,
  input  wire         m_axil_wready,
  input  wire [1:0]   m_axil_bresp,
  input  wire         m_axil_bvalid,
  output wire         m_axil_bready,
  output wire [31:0]  m_axil_araddr,
  output wire [2:0]   m_axil_arprot,
  output wire         m_axil_arvalid,
  input  wire         m_axil_arready,
  input  wire [31:0]  m_axil_rdata,
  input  wire [1:0]   m_axil_rresp,
  input  wire         m_axil_rvalid,
  output wire         m_axil_rready,

  input  wire [63:0]  xgmii_rxd,
  input  wire [7:0]   xgmii_rxc,
  output wire [63:0]  xgmii_txd,
  output wire [7:0]   xgmii_txc,
  input  wire [7:0]   pcs_core_status,       // 10G PCS/PMA core_status, [0] = PCS block lock

  input  wire         pcie_up,
  input  wire [127:0] s_h2c_tdata,
  input  wire [15:0]  s_h2c_tkeep,
  input  wire         s_h2c_tvalid,
  output wire         s_h2c_tready,
  input  wire         s_h2c_tlast,
  output wire [127:0] m_c2h_tdata,
  output wire [15:0]  m_c2h_tkeep,
  output wire         m_c2h_tvalid,
  input  wire         m_c2h_tready,
  output wire         m_c2h_tlast,

  input  wire [31:0]  adc_data_0, adc_data_1, adc_data_2, adc_data_3,
  output wire [31:0]  dac_data_0, dac_data_1, dac_data_2, dac_data_3,

  input  wire         pps_ext,
  output wire [3:0]   tdd_pins,
  // KC705 front panel (see rtl/panel/status_panel.v)
  input  wire         jesd_tx_sync,
  input  wire         jesd_orx_sync,
  input  wire         panel_btn,
  output wire [7:0]   panel_led,
  output wire [6:0]   panel_lcd,
  output wire         panel_led_fw,
  output wire         panel_lcd_fw,

  input  wire         calib_done,
  output wire [3:0]   m_axi_awid,   output wire [31:0] m_axi_awaddr, output wire [7:0] m_axi_awlen,
  output wire [2:0]   m_axi_awsize, output wire [1:0] m_axi_awburst, output wire m_axi_awlock,
  output wire [3:0]   m_axi_awcache, output wire [2:0] m_axi_awprot, output wire m_axi_awvalid,
  input  wire         m_axi_awready,
  output wire [511:0] m_axi_wdata,  output wire [63:0] m_axi_wstrb, output wire m_axi_wlast,
  output wire         m_axi_wvalid, input  wire m_axi_wready,
  input  wire [3:0]   m_axi_bid,    input  wire [1:0] m_axi_bresp, input wire m_axi_bvalid,
  output wire         m_axi_bready,
  output wire [3:0]   m_axi_arid,   output wire [31:0] m_axi_araddr, output wire [7:0] m_axi_arlen,
  output wire [2:0]   m_axi_arsize, output wire [1:0] m_axi_arburst, output wire m_axi_arlock,
  output wire [3:0]   m_axi_arcache, output wire [2:0] m_axi_arprot, output wire m_axi_arvalid,
  input  wire         m_axi_arready,
  input  wire [3:0]   m_axi_rid,    input  wire [511:0] m_axi_rdata, input wire [1:0] m_axi_rresp,
  input  wire         m_axi_rlast,  input  wire m_axi_rvalid, output wire m_axi_rready
);
  assign m_axil_awprot = 3'd0;
  assign m_axil_arprot = 3'd0;

  // ---- device DNA (57 bits), read once after configuration on the packet clock
  wire       dna_dout;
  reg        dna_read = 1'b0, dna_shift = 1'b0;
  reg  [6:0] dna_cnt = 7'd0;
  reg [56:0] dna = 57'd0;
  reg [1:0]  dna_st = 2'd0;
  reg [3:0]  dna_div = 4'd0;           // DNA_PORT CLK <= 100 MHz: run at pkt_clk / 16
  reg        dna_clk = 1'b0;
  always @(posedge pkt_clk) begin
    dna_div <= dna_div + 1'b1;
    if (dna_div == 4'd0) dna_clk <= 1'b0;
    if (dna_div == 4'd8) begin
      dna_clk <= 1'b1;
      case (dna_st)
        2'd0: begin dna_read <= 1'b1; dna_st <= 2'd1; end
        2'd1: begin dna_read <= 1'b0; dna_shift <= 1'b1; dna_st <= 2'd2; end
        2'd2: begin
          dna <= {dna[55:0], dna_dout};
          dna_cnt <= dna_cnt + 1'b1;
          if (dna_cnt == 7'd56) begin dna_shift <= 1'b0; dna_st <= 2'd3; end
        end
        default: ;
      endcase
    end
  end
  DNA_PORT #(.SIM_DNA_VALUE(57'h0)) u_dna (.DOUT(dna_dout), .CLK(dna_clk), .DIN(1'b0), .READ(dna_read),
                                           .SHIFT(dna_shift));

  kc705_dp_core #(
    .FPGA_VERSION(FPGA_VERSION), .GIT_HASH(GIT_HASH), .BUILD_TIME(BUILD_TIME), .AXI_WINDOW(AXI_WINDOW),
    .DDR_AW(32), .DDR_BASE(DDR_BASE)
  ) u_core (
    .pkt_clk(pkt_clk), .pkt_rst(pkt_rst), .dev_clk(dev_clk), .dev_rst(dev_rst), .eth_clk(eth_clk),
    .eth_rst(eth_rst), .pcie_clk(pcie_clk), .pcie_rst(!pcie_rstn), .ui_clk(ui_clk), .ui_rst(ui_rst),
    .s_axil_awaddr(s_axil_awaddr), .s_axil_awvalid(s_axil_awvalid), .s_axil_awready(s_axil_awready),
    .s_axil_wdata(s_axil_wdata), .s_axil_wstrb(s_axil_wstrb), .s_axil_wvalid(s_axil_wvalid),
    .s_axil_wready(s_axil_wready), .s_axil_bresp(s_axil_bresp), .s_axil_bvalid(s_axil_bvalid),
    .s_axil_bready(s_axil_bready), .s_axil_araddr(s_axil_araddr), .s_axil_arvalid(s_axil_arvalid),
    .s_axil_arready(s_axil_arready), .s_axil_rdata(s_axil_rdata), .s_axil_rresp(s_axil_rresp),
    .s_axil_rvalid(s_axil_rvalid), .s_axil_rready(s_axil_rready), .mbox_irq(mbox_irq),
    .m_axil_awaddr(m_axil_awaddr), .m_axil_awvalid(m_axil_awvalid), .m_axil_awready(m_axil_awready),
    .m_axil_wdata(m_axil_wdata), .m_axil_wstrb(m_axil_wstrb), .m_axil_wvalid(m_axil_wvalid),
    .m_axil_wready(m_axil_wready), .m_axil_bresp(m_axil_bresp), .m_axil_bvalid(m_axil_bvalid),
    .m_axil_bready(m_axil_bready), .m_axil_araddr(m_axil_araddr), .m_axil_arvalid(m_axil_arvalid),
    .m_axil_arready(m_axil_arready), .m_axil_rdata(m_axil_rdata), .m_axil_rresp(m_axil_rresp),
    .m_axil_rvalid(m_axil_rvalid), .m_axil_rready(m_axil_rready),
    .xgmii_rxd(xgmii_rxd), .xgmii_rxc(xgmii_rxc), .xgmii_txd(xgmii_txd), .xgmii_txc(xgmii_txc),
    .sfp_up(pcs_core_status[0]),
    .pcie_up(pcie_up), .s_h2c_tdata(s_h2c_tdata), .s_h2c_tvalid(s_h2c_tvalid), .s_h2c_tready(s_h2c_tready),
    .s_h2c_tlast(s_h2c_tlast), .m_c2h_tdata(m_c2h_tdata), .m_c2h_tkeep(m_c2h_tkeep),
    .m_c2h_tvalid(m_c2h_tvalid), .m_c2h_tready(m_c2h_tready), .m_c2h_tlast(m_c2h_tlast),
    .adc_data_0(adc_data_0), .adc_data_1(adc_data_1), .adc_data_2(adc_data_2), .adc_data_3(adc_data_3),
    .dac_data_0(dac_data_0), .dac_data_1(dac_data_1), .dac_data_2(dac_data_2), .dac_data_3(dac_data_3),
    .dna(dna), .pps_ext(pps_ext), .tdd_pins(tdd_pins), .time_now_dev(),
    .jesd_tx_sync(jesd_tx_sync), .jesd_orx_sync(jesd_orx_sync), .panel_btn(panel_btn),
    .panel_led(panel_led), .panel_lcd(panel_lcd), .panel_led_fw(panel_led_fw), .panel_lcd_fw(panel_lcd_fw),
    .calib_done(calib_done),
    .m_axi_awid(m_axi_awid), .m_axi_awaddr(m_axi_awaddr), .m_axi_awlen(m_axi_awlen), .m_axi_awsize(m_axi_awsize),
    .m_axi_awburst(m_axi_awburst), .m_axi_awlock(m_axi_awlock), .m_axi_awcache(m_axi_awcache),
    .m_axi_awprot(m_axi_awprot), .m_axi_awvalid(m_axi_awvalid), .m_axi_awready(m_axi_awready),
    .m_axi_wdata(m_axi_wdata), .m_axi_wstrb(m_axi_wstrb), .m_axi_wlast(m_axi_wlast), .m_axi_wvalid(m_axi_wvalid),
    .m_axi_wready(m_axi_wready), .m_axi_bid(m_axi_bid), .m_axi_bresp(m_axi_bresp), .m_axi_bvalid(m_axi_bvalid),
    .m_axi_bready(m_axi_bready), .m_axi_arid(m_axi_arid), .m_axi_araddr(m_axi_araddr), .m_axi_arlen(m_axi_arlen),
    .m_axi_arsize(m_axi_arsize), .m_axi_arburst(m_axi_arburst), .m_axi_arlock(m_axi_arlock),
    .m_axi_arcache(m_axi_arcache), .m_axi_arprot(m_axi_arprot), .m_axi_arvalid(m_axi_arvalid),
    .m_axi_arready(m_axi_arready), .m_axi_rid(m_axi_rid), .m_axi_rdata(m_axi_rdata), .m_axi_rresp(m_axi_rresp),
    .m_axi_rlast(m_axi_rlast), .m_axi_rvalid(m_axi_rvalid), .m_axi_rready(m_axi_rready));
endmodule
`default_nettype wire
