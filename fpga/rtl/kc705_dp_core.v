// KC705 + AD9378 data-path core: everything between the ADI JESD transport layers, the DDR3 MIG,
// the XDMA streams and the 10GbE PCS, plus the host register file.
//
// Clock domains
//   dev_clk  245.76 MHz  JESD device clock, 2 samples per channel per clock (SPC = 2)
//   pkt_clk  250 MHz     registers, packet framing, transport selection, credits
//   eth_clk  156.25 MHz  XGMII / UDP stack
//   pcie_clk XDMA axi_aclk (AXI-ST H2C/C2H, 128-bit)
//   ui_clk   MIG user clock (AXI4 512-bit)
//
// Time base: time_now is the sample time of the samples on the adc_* and dac_* ports in this cycle.
//
// JESD ports follow the ADI TPL layout: one 32-bit word per converter per clock, earlier sample in
// [15:0]. Converters: 0 = I0, 1 = Q0, 2 = I1, 3 = Q1 (Tx and ORx alike).
`timescale 1ns/1ps
`default_nettype none
module kc705_dp_core #(
  parameter [31:0] FPGA_VERSION = 32'h00_01_0000,
  parameter [31:0] GIT_HASH     = 32'h0000_0000,
  parameter [31:0] BUILD_TIME   = 32'h0000_0000,
  parameter [31:0] CAPS         = 32'h0000_125F,   // 1 ORx, 2 Tx, RESAMP|TDD|SC12|DDR3|SFP|PCIE
  parameter        DDR_AW       = 30,
  parameter [31:0] DDR_SIZE     = 32'h3C00_0000,   // burst region size reported in BURST.DDR_SIZE
  parameter [31:0] DDR_BASE     = 32'h0000_0000,   // AXI address of burst offset 0
  parameter [31:0] AXI_WINDOW   = 32'h7C00_0000,   // where the host register window sits on the AXI map
  parameter        TX_FIFO_WORDS  = 16384,    // 256 KB: about 266 us of host data at 983 MB/s (x2)
  parameter        ORX_FIFO_WORDS = 32768,   // 512 KB: 7 packets of 64 KB (a slot needs room for a whole packet)
  parameter        BURST_FIFO_BYTES = 32768,
  parameter        CREDIT_KEEPALIVE = 250000,
  parameter        LOAD_QUIET = 64,                 // dev cycles of no load data before LOAD_DONE acts
  parameter        PANEL_CLK_HZ = 250000000         // pkt_clk rate for the panel's 1 s / LCD timing (scaled in sims)
) (
  // ---------------------------------------------------------------- clocks / resets
  input  wire         pkt_clk,
  input  wire         pkt_rst,
  input  wire         dev_clk,
  input  wire         dev_rst,
  input  wire         eth_clk,
  input  wire         eth_rst,
  input  wire         pcie_clk,
  input  wire         pcie_rst,
  input  wire         ui_clk,
  input  wire         ui_rst,
  // ---------------------------------------------------------------- register slave (pkt_clk)
  input  wire [15:0]  s_axil_awaddr,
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
  input  wire         s_axil_arvalid,
  output wire         s_axil_arready,
  output wire [31:0]  s_axil_rdata,
  output wire [1:0]   s_axil_rresp,
  output wire         s_axil_rvalid,
  input  wire         s_axil_rready,
  output wire         mbox_irq,           // pkt_clk pulse, to the MicroBlaze interrupt controller
  // ---------------------------------------------------------------- UDP control master (eth_clk)
  output wire [31:0]  m_axil_awaddr,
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
  output wire         m_axil_arvalid,
  input  wire         m_axil_arready,
  input  wire [31:0]  m_axil_rdata,
  input  wire [1:0]   m_axil_rresp,
  input  wire         m_axil_rvalid,
  output wire         m_axil_rready,
  // ---------------------------------------------------------------- 10GbE (eth_clk)
  input  wire [63:0]  xgmii_rxd,
  input  wire [7:0]   xgmii_rxc,
  output wire [63:0]  xgmii_txd,
  output wire [7:0]   xgmii_txc,
  input  wire         sfp_up,             // PCS block lock (any clock)
  // ---------------------------------------------------------------- XDMA AXI-ST (pcie_clk)
  input  wire         pcie_up,            // user_lnk_up (any clock)
  input  wire [127:0] s_h2c_tdata,
  input  wire         s_h2c_tvalid,
  output wire         s_h2c_tready,
  input  wire         s_h2c_tlast,
  output wire [127:0] m_c2h_tdata,
  output wire [15:0]  m_c2h_tkeep,
  output wire         m_c2h_tvalid,
  input  wire         m_c2h_tready,
  output wire         m_c2h_tlast,
  // ---------------------------------------------------------------- JESD TPL (dev_clk)
  input  wire [31:0]  adc_data_0, adc_data_1, adc_data_2, adc_data_3,
  output wire [31:0]  dac_data_0, dac_data_1, dac_data_2, dac_data_3,
  // ---------------------------------------------------------------- misc
  input  wire [56:0]  dna,                // device DNA (static after start-up)
  input  wire         pps_ext,            // asynchronous PPS input
  output wire [3:0]   tdd_pins,           // dev_clk: {lna, pa, orx_en, tx_en}
  output wire [63:0]  time_now_dev,       // dev_clk (for ILA / debug)
  // ---------------------------------------------------------------- KC705 front panel (pkt_clk)
  input  wire         jesd_tx_sync,       // AD9378 deframer SYNC~ (asynchronous)
  input  wire         jesd_orx_sync,      // FPGA ORx receiver SYNC~ (asynchronous)
  input  wire         panel_btn,          // centre push button GPIO_SW_C (asynchronous): clears errors
  output wire [7:0]   panel_led,          // GPIO_LED_7..0
  output wire [6:0]   panel_lcd,          // {E, RS, RW, DB7..DB4}
  output wire         panel_led_fw,       // PANEL.CTRL: LEDs belong to the firmware GPIO
  output wire         panel_lcd_fw,       // PANEL.CTRL: LCD belongs to the firmware axi_gpio_lcd
  // ---------------------------------------------------------------- DDR3 (ui_clk)
  input  wire         calib_done,
  output wire [3:0]   m_axi_awid,   output wire [DDR_AW-1:0] m_axi_awaddr, output wire [7:0] m_axi_awlen,
  output wire [2:0]   m_axi_awsize, output wire [1:0] m_axi_awburst, output wire m_axi_awlock,
  output wire [3:0]   m_axi_awcache, output wire [2:0] m_axi_awprot, output wire m_axi_awvalid,
  input  wire         m_axi_awready,
  output wire [511:0] m_axi_wdata,  output wire [63:0] m_axi_wstrb, output wire m_axi_wlast,
  output wire         m_axi_wvalid, input  wire m_axi_wready,
  input  wire [3:0]   m_axi_bid,    input  wire [1:0] m_axi_bresp, input wire m_axi_bvalid,
  output wire         m_axi_bready,
  output wire [3:0]   m_axi_arid,   output wire [DDR_AW-1:0] m_axi_araddr, output wire [7:0] m_axi_arlen,
  output wire [2:0]   m_axi_arsize, output wire [1:0] m_axi_arburst, output wire m_axi_arlock,
  output wire [3:0]   m_axi_arcache, output wire [2:0] m_axi_arprot, output wire m_axi_arvalid,
  input  wire         m_axi_arready,
  input  wire [3:0]   m_axi_rid,    input  wire [511:0] m_axi_rdata, input wire [1:0] m_axi_rresp,
  input  wire         m_axi_rlast,  input  wire m_axi_rvalid, output wire m_axi_rready
);
  // ================================================================ register file (pkt_clk)
  wire [31:0] r_sample_rate;
  wire [1:0]  r_xport_sel;
  wire [47:0] r_mac;
  wire [31:0] r_ip, r_netmask, r_host_ip, r_credit_interval, r_udp_payload;
  wire [15:0] r_host_rx_port, r_host_tx_port;
  wire [63:0] r_time_set;
  wire        r_time_set_now, r_time_set_pps;
  wire [1:0]  r_pps_src;
  wire        r_tx_enable, r_tx_flush, r_tx_sc12;
  wire [1:0]  r_tx_mask;
  wire        r_orx_enable, r_orx_flush, r_orx_timed, r_orx_sc12;
  // dev_clk reset: registered and replicated (max_fanout) so no single net drives every dev_clk reset
  (* max_fanout = 128 *) reg dev_rst_q = 1'b1;
  always @(posedge dev_clk) dev_rst_q <= dev_rst;

  wire [1:0]  r_orx_mask, r_orx_src, r_tx_interp, r_orx_decim;
  wire [31:0] r_orx_pkt_bytes;
  wire [63:0] r_orx_start, r_orx_nsamp;
  wire        r_b_arm, r_b_abort, r_b_load, r_b_load_done, r_b_readback;
  wire [2:0]  r_b_mode;
  wire [31:0] r_b_tx_base, r_b_tx_len, r_b_tx_rep, r_b_orx_base, r_b_orx_len;
  wire [63:0] r_b_trig;
  wire [1:0]  r_tdd_ctrl;
  wire [31:0] r_tdd_frame, r_tdd_tx_on, r_tdd_tx_off, r_tdd_orx_on, r_tdd_orx_off;
  wire [31:0] r_tdd_pa_on, r_tdd_pa_off, r_tdd_lna_on, r_tdd_lna_off, r_tdd_gpio, r_tdd_pol;

  // status into the register file (pkt_clk)
  wire [1:0]  p_xport_active;
  wire        p_pcie_up, p_sfp_up;
  wire        p_udp_rx, p_udp_tx, p_udp_drop;
  wire [63:0] p_time_now, p_pps_last;
  wire [31:0] p_pps_count;
  wire        p_tx_running, p_tx_in_burst;
  wire [31:0] p_tx_underflows, p_tx_late, p_tx_eob;
  wire        p_tx_seqerr;
  wire [31:0] p_tx_level, p_tx_size, p_tx_last_seq;
  wire        p_orx_running, p_orx_done;
  wire [31:0] p_orx_ovf, p_orx_level, p_orx_lost, p_c2h_level;
  wire [8:0]  p_b_status;
  wire [31:0] p_b_errors, p_b_loaded;
  wire [1:0]  r_panel_ctrl;
  wire        r_panel_clr;
  wire [6:0]  p_panel_err;
  wire [31:0] p_panel_tx_rate, p_panel_orx_rate;

  kc705_regs #(
    .FPGA_VERSION(FPGA_VERSION), .GIT_HASH(GIT_HASH), .BUILD_TIME(BUILD_TIME), .CAPS(CAPS),
    .DDR_SIZE(DDR_SIZE), .TX_FIFO_BYTES(TX_FIFO_WORDS * 16)
  ) u_regs (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axil_awaddr(s_axil_awaddr), .s_axil_awvalid(s_axil_awvalid), .s_axil_awready(s_axil_awready),
    .s_axil_wdata(s_axil_wdata), .s_axil_wstrb(s_axil_wstrb), .s_axil_wvalid(s_axil_wvalid),
    .s_axil_wready(s_axil_wready), .s_axil_bresp(s_axil_bresp), .s_axil_bvalid(s_axil_bvalid),
    .s_axil_bready(s_axil_bready), .s_axil_araddr(s_axil_araddr), .s_axil_arvalid(s_axil_arvalid),
    .s_axil_arready(s_axil_arready), .s_axil_rdata(s_axil_rdata), .s_axil_rresp(s_axil_rresp),
    .s_axil_rvalid(s_axil_rvalid), .s_axil_rready(s_axil_rready),
    .dna(dna), .sample_rate(r_sample_rate),
    .xport_sel(r_xport_sel), .xport_active(p_xport_active), .pcie_up(p_pcie_up), .sfp_up(p_sfp_up),
    .mac_addr(r_mac), .ip_addr(r_ip), .netmask(r_netmask), .host_ip(r_host_ip),
    .host_rx_port(r_host_rx_port), .host_tx_port(r_host_tx_port), .credit_interval(r_credit_interval),
    .udp_payload(r_udp_payload), .udp_rx_pkt(p_udp_rx), .udp_tx_pkt(p_udp_tx), .udp_drop(p_udp_drop),
    .time_now(p_time_now), .time_set(r_time_set), .time_set_now(r_time_set_now),
    .time_set_pps(r_time_set_pps), .pps_src(r_pps_src), .pps_count(p_pps_count), .pps_last(p_pps_last),
    .tx_enable(r_tx_enable), .tx_flush(r_tx_flush), .tx_chan_mask(r_tx_mask), .tx_sc12(r_tx_sc12),
    .tx_running(p_tx_running), .tx_in_burst(p_tx_in_burst), .tx_underflows(p_tx_underflows),
    .tx_late(p_tx_late), .tx_eob_acks(p_tx_eob), .tx_seqerr(p_tx_seqerr), .tx_fifo_level(p_tx_level),
    .tx_last_seq(p_tx_last_seq),
    .orx_enable(r_orx_enable), .orx_flush(r_orx_flush), .orx_timed(r_orx_timed),
    .orx_chan_mask(r_orx_mask), .orx_sc12(r_orx_sc12), .orx_running(p_orx_running),
    .orx_done(p_orx_done), .orx_overflows(p_orx_ovf), .orx_pkt_bytes(r_orx_pkt_bytes),
    .orx_start_time(r_orx_start), .orx_num_samps(r_orx_nsamp), .orx_fifo_level(p_orx_level),
    .orx_lost_samps(p_orx_lost), .c2h_level(p_c2h_level),
    .orx_src(r_orx_src), .tx_interp(r_tx_interp), .orx_decim(r_orx_decim),
    .burst_arm(r_b_arm), .burst_abort(r_b_abort), .burst_load(r_b_load), .burst_load_done(r_b_load_done),
    .burst_readback(r_b_readback), .burst_mode(r_b_mode), .burst_tx_base(r_b_tx_base),
    .burst_tx_len(r_b_tx_len), .burst_tx_repeat(r_b_tx_rep), .burst_orx_base(r_b_orx_base),
    .burst_orx_len(r_b_orx_len), .burst_trig_time(r_b_trig), .burst_status(p_b_status),
    .burst_errors(p_b_errors), .burst_loaded_bytes(p_b_loaded),
    .tdd_ctrl(r_tdd_ctrl), .tdd_frame_len(r_tdd_frame), .tdd_tx_on(r_tdd_tx_on), .tdd_tx_off(r_tdd_tx_off),
    .tdd_orx_on(r_tdd_orx_on), .tdd_orx_off(r_tdd_orx_off), .tdd_pa_on(r_tdd_pa_on), .tdd_pa_off(r_tdd_pa_off),
    .tdd_lna_on(r_tdd_lna_on), .tdd_lna_off(r_tdd_lna_off), .tdd_gpio_out(r_tdd_gpio),
    .tdd_gpio_pol(r_tdd_pol), .mbox_irq(mbox_irq),
    .panel_ctrl(r_panel_ctrl), .panel_err_clr(r_panel_clr), .panel_errors(p_panel_err),
    .panel_tx_rate(p_panel_tx_rate), .panel_orx_rate(p_panel_orx_rate), .panel_leds(panel_led));

  // ================================================================ pkt -> dev configuration
  // Quasi-static settings cross with 2-flop synchronisers (set_false_path / max_delay in the XDC);
  // they are written before the enable or command that uses them. Enables and command pulses are
  // delayed in the dev domain so that the settings have settled when they arrive.
  wire [31:0] d_sample_rate;
  wire [63:0] d_time_set, d_orx_start, d_orx_nsamp, d_b_trig;
  wire [1:0]  d_pps_src, d_tx_mask, d_orx_mask, d_orx_src, d_tdd_ctrl, d_tx_interp, d_orx_decim;
  wire        d_tx_sc12, d_orx_sc12, d_orx_timed;
  wire [31:0] d_orx_pkt_bytes;
  wire [2:0]  d_b_mode;
  wire [31:0] d_b_tx_base, d_b_tx_len, d_b_tx_rep, d_b_orx_base, d_b_orx_len;
  wire [31:0] d_tdd_frame, d_tdd_tx_on, d_tdd_tx_off, d_tdd_orx_on, d_tdd_orx_off;
  wire [31:0] d_tdd_pa_on, d_tdd_pa_off, d_tdd_lna_on, d_tdd_lna_off, d_tdd_gpio, d_tdd_pol;
  wire        d_tx_en_raw, d_orx_en_raw;

  // PCIe and UDP packets have different payload sizes
  reg  [31:0] p_pkt_bytes;
  always @(posedge pkt_clk) p_pkt_bytes <= (p_xport_active == 2'd2) ? r_udp_payload : r_orx_pkt_bytes;

  localparam CFG_W = 32+64*4+2*7+3+32+3+32*5+32*11;
  wire [CFG_W-1:0] cfg_raw;
  cdc_bits #(.W(CFG_W)) u_cfg_dev (.clk(dev_clk),
    .d({r_tx_interp, r_orx_decim, r_sample_rate, r_time_set, r_orx_start, r_orx_nsamp, r_b_trig,
        r_pps_src, r_tx_mask, r_orx_mask, r_orx_src, r_tdd_ctrl,
        r_tx_sc12, r_orx_sc12, r_orx_timed, p_pkt_bytes, r_b_mode,
        r_b_tx_base, r_b_tx_len, r_b_tx_rep, r_b_orx_base, r_b_orx_len,
        r_tdd_frame, r_tdd_tx_on, r_tdd_tx_off, r_tdd_orx_on, r_tdd_orx_off,
        r_tdd_pa_on, r_tdd_pa_off, r_tdd_lna_on, r_tdd_lna_off, r_tdd_gpio, r_tdd_pol}),
    .q(cfg_raw));
  // Static configuration: one more register after the synchroniser, replicated by synthesis so the
  // ASYNC_REG flops (kept together) do not drive the whole dev_clk domain (timing).
  (* max_fanout = 32 *) reg [CFG_W-1:0] cfg_q = {CFG_W{1'b0}};
  always @(posedge dev_clk) cfg_q <= cfg_raw;
  assign {d_tx_interp, d_orx_decim, d_sample_rate, d_time_set, d_orx_start, d_orx_nsamp, d_b_trig,
        d_pps_src, d_tx_mask, d_orx_mask, d_orx_src, d_tdd_ctrl,
        d_tx_sc12, d_orx_sc12, d_orx_timed, d_orx_pkt_bytes, d_b_mode,
        d_b_tx_base, d_b_tx_len, d_b_tx_rep, d_b_orx_base, d_b_orx_len,
        d_tdd_frame, d_tdd_tx_on, d_tdd_tx_off, d_tdd_orx_on, d_tdd_orx_off,
        d_tdd_pa_on, d_tdd_pa_off, d_tdd_lna_on, d_tdd_lna_off, d_tdd_gpio, d_tdd_pol} = cfg_q;
  cdc_bits #(.W(2)) u_en_dev (.clk(dev_clk), .d({r_tx_enable, r_orx_enable}), .q({d_tx_en_raw, d_orx_en_raw}));

  wire [8:0] d_cmd_raw;
  cdc_pulse u_c0 (.src_clk(pkt_clk), .src_pulse(r_time_set_now), .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[0]));
  cdc_pulse u_c1 (.src_clk(pkt_clk), .src_pulse(r_time_set_pps), .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[1]));
  cdc_pulse u_c2 (.src_clk(pkt_clk), .src_pulse(r_tx_flush),     .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[2]));
  cdc_pulse u_c3 (.src_clk(pkt_clk), .src_pulse(r_orx_flush),    .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[3]));
  cdc_pulse u_c4 (.src_clk(pkt_clk), .src_pulse(r_b_arm),        .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[4]));
  cdc_pulse u_c5 (.src_clk(pkt_clk), .src_pulse(r_b_abort),      .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[5]));
  cdc_pulse u_c6 (.src_clk(pkt_clk), .src_pulse(r_b_load),       .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[6]));
  cdc_pulse u_c7 (.src_clk(pkt_clk), .src_pulse(r_b_load_done),  .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[7]));
  cdc_pulse u_c8 (.src_clk(pkt_clk), .src_pulse(r_b_readback),   .dst_clk(dev_clk), .dst_pulse(d_cmd_raw[8]));

  reg [8:0] cmd_d1, cmd_d2, cmd_d3, cmd;
  reg [3:0] tx_en_sr, orx_en_sr;
  always @(posedge dev_clk) begin
    cmd_d1 <= d_cmd_raw; cmd_d2 <= cmd_d1; cmd_d3 <= cmd_d2; cmd <= cmd_d3;
    tx_en_sr  <= {tx_en_sr[2:0], d_tx_en_raw};
    orx_en_sr <= {orx_en_sr[2:0], d_orx_en_raw};
  end
  wire c_set_now = cmd[0], c_set_pps = cmd[1], c_tx_flush = cmd[2], c_orx_flush = cmd[3];
  wire c_arm = cmd[4], c_abort = cmd[5], c_load = cmd[6], c_load_done_req = cmd[7], c_readback = cmd[8];

  // TX.CTRL.FLUSH: drop the Tx engine's enable for a few clocks (empties FIFOs and timed state)
  reg [3:0] tx_flush_cnt;
  always @(posedge dev_clk) begin
    if (dev_rst_q) tx_flush_cnt <= 0;
    else if (c_tx_flush) tx_flush_cnt <= 4'd15;
    else if (tx_flush_cnt != 0) tx_flush_cnt <= tx_flush_cnt - 1;
  end
  wire        b_load_mode;
  wire        tx_en = (tx_en_sr[3] || b_load_mode) && (tx_flush_cnt == 0);
  wire        orx_en_reg = orx_en_sr[3];

  // ================================================================ time base (dev_clk)
  wire [63:0] time_now;
  wire        pps;
  wire [31:0] pps_count;
  wire [63:0] pps_last;
  timekeeper #(.SPC(2)) u_time (
    .clk(dev_clk), .rst(dev_rst_q), .set_val(d_time_set), .set_now(c_set_now), .set_next_pps(c_set_pps),
    .pps_src(d_pps_src), .sample_rate(d_sample_rate), .pps_ext(pps_ext),
    .time_now(time_now), .pps(pps), .pps_count(pps_count), .pps_last(pps_last), .set_armed());
  assign time_now_dev = time_now;
  // DAC time of a word taken this cycle: iq_unpack register (2 ticks), or the interpolator latency
  // (tx_interp.v; measured in test_resample.py)
  reg  [63:0] time_out = 64'd0;   // time_now advances by 2 per clock, so this register equals time_now + lat
  // Interpolated: the DAC delay is 51 / 117 / 225 ticks (tx_interp + the dac_bus register; tx_dly
  // below). tx_interp pulls on a grid phased so that a word stamped T (a multiple of the pull cadence)
  // reaches the DAC at T + 1, so the release offset is delay - 1.
  wire [63:0] tx_lat = (d_tx_interp == 2'd1) ? 64'd50 : (d_tx_interp == 2'd2) ? 64'd116 :
                       (d_tx_interp == 2'd3) ? 64'd224 : 64'd4;
  always @(posedge dev_clk) time_out <= time_now + tx_lat + 64'd2;
  // exact DAC time of a word taken this cycle (no cadence rounding): the burst engine starts its
  // capture at the first played sample's time, so a digital loopback lines up to the tick
  reg  [63:0] play_time = 64'd0;
  wire [63:0] tx_dly = (d_tx_interp == 2'd1) ? 64'd51 : (d_tx_interp == 2'd2) ? 64'd117 :
                       (d_tx_interp == 2'd3) ? 64'd225 : 64'd4;
  always @(posedge dev_clk) play_time <= time_now + tx_dly + 64'd2;

  // ================================================================ Tx path (pkt -> dev)
  wire [127:0] eng_rx_tdata;   // transport -> Tx engine
  wire         eng_rx_tvalid, eng_rx_tready, eng_rx_tlast;
  // skid register between the transport and the Tx engine (pkt_clk timing: the engine's FIFO-full
  // compare no longer reaches the transport's FIFO read enables)
  wire [127:0] eng_q_tdata;
  wire         eng_q_tvalid, eng_q_tready, eng_q_tlast;
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0), .REG_TYPE(2)) u_eng_reg (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata(eng_rx_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(eng_rx_tvalid), .s_axis_tready(eng_rx_tready),
    .s_axis_tlast(eng_rx_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(eng_q_tdata), .m_axis_tkeep(), .m_axis_tvalid(eng_q_tvalid), .m_axis_tready(eng_q_tready),
    .m_axis_tlast(eng_q_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
  wire [127:0] tx_m_tdata, tx_ld_tdata;
  wire         tx_m_tready, tx_m_tvalid, tx_ld_tvalid, tx_ld_tready, tx_ld_tlast;
  wire         tx_in_burst, tx_uf_p, tx_late_p, tx_eob_p, tx_cons_p;
  wire         tx_seqerr_p, tx_bad_p, tx_word_p;
  tx_engine #(.FIFO_WORDS(TX_FIFO_WORDS)) u_tx (
    .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .s_axis_tdata(eng_q_tdata), .s_axis_tvalid(eng_q_tvalid), .s_axis_tready(eng_q_tready),
    .s_axis_tlast(eng_q_tlast), .last_seq(p_tx_last_seq), .seqerr_pulse(tx_seqerr_p), .badpkt_pulse(tx_bad_p),
    .fifo_level_bytes(p_tx_level), .fifo_size_bytes(p_tx_size),
    .clk(dev_clk), .rst(dev_rst_q), .enable(tx_en), .fmt_sc12(d_tx_sc12), .load_mode(b_load_mode),
    .time_now(time_out), .m_axis_tdata(tx_m_tdata), .m_axis_tvalid(tx_m_tvalid), .m_axis_tready(tx_m_tready),
    .m_load_tdata(tx_ld_tdata), .m_load_tvalid(tx_ld_tvalid), .m_load_tready(tx_ld_tready),
    .m_load_tlast(tx_ld_tlast), .in_burst(tx_in_burst), .underflow_pulse(tx_uf_p), .late_pulse(tx_late_p),
    .eob_pulse(tx_eob_p), .consumed_pulse(tx_cons_p), .word_taken(tx_word_p));
  assign p_tx_seqerr = tx_seqerr_p | tx_bad_p;

  // ================================================================ DDR3 burst engine (dev + ui)
  wire [127:0] b_play_tdata, b_rb_tdata;
  wire         b_play_active, b_play_tready, b_rb_tvalid, b_rb_room, b_rb_active, b_err_p;
  wire [8:0]   b_status;
  wire [31:0]  b_loaded;
  wire [63:0]  b_cap_time;
  wire [127:0] pk_data;
  wire         pk_valid;
  reg  [127:0] pk_data_r;            // registered ORx source (see the ORx section)
  reg          pk_valid_r = 1'b0;
  reg  [63:0]  pk_t_r, pk_tn_r;
  wire [63:0]  pk_t;

  // LOAD_DONE acts only once the Tx engine's load stream has gone quiet: the host sends it after
  // TX.LAST_SEQ shows the last packet accepted, but those words may still be crossing clocks.
  reg        ld_pend;
  reg [7:0]  ld_quiet;
  reg        c_load_done;
  always @(posedge dev_clk) begin
    c_load_done <= 1'b0;
    if (dev_rst_q || c_abort) begin
      ld_pend <= 1'b0; ld_quiet <= 0;
    end else begin
      if (c_load_done_req) ld_pend <= 1'b1;
      ld_quiet <= tx_ld_tvalid ? 8'd0 : (ld_quiet == 8'hFF ? ld_quiet : ld_quiet + 1);
      if (ld_pend && ld_quiet >= LOAD_QUIET) begin ld_pend <= 1'b0; c_load_done <= 1'b1; end
    end
  end

  burst_engine #(.AW(DDR_AW), .FIFO_BYTES(BURST_FIFO_BYTES)) u_burst (
    .clk(dev_clk), .rst(dev_rst_q), .time_now(time_out), .play_time(play_time),
    .arm(c_arm), .abort(c_abort), .load(c_load), .load_done(c_load_done), .readback(c_readback),
    .mode(d_b_mode), .tx_base(d_b_tx_base + DDR_BASE), .tx_len(d_b_tx_len), .tx_repeat(d_b_tx_rep),
    .orx_base(d_b_orx_base + DDR_BASE), .orx_len(d_b_orx_len), .trig_time(d_b_trig),
    .status(b_status), .err_pulse(b_err_p), .loaded_bytes(b_loaded), .load_mode(b_load_mode),
    .s_load_tdata(tx_ld_tdata), .s_load_tvalid(tx_ld_tvalid), .s_load_tready(tx_ld_tready),
    .play_active(b_play_active), .m_play_tdata(b_play_tdata), .m_play_tready(b_play_tready),
    .s_cap_data(pk_data_r), .s_cap_valid(pk_valid_r), .s_cap_time(pk_t_r), .cap_time(b_cap_time),
    .m_rb_tdata(b_rb_tdata), .m_rb_tvalid(b_rb_tvalid), .m_rb_room(b_rb_room), .rb_active(b_rb_active),
    .ui_clk(ui_clk), .ui_rst(ui_rst), .calib_done(calib_done),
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

  // ================================================================ DAC: source select + channel unpack
  wire         up_ready, up_ready_1, up_ready_i;
  wire [127:0] dac_bus, dac_bus_1, dac_bus_i;   // {ch1 t+1, ch0 t+1, ch1 t, ch0 t}, samples {Q,I}
  wire [127:0] dac_src = b_play_active ? b_play_tdata : (tx_m_tvalid ? tx_m_tdata : 128'd0);
  assign b_play_tready = b_play_active && up_ready;
  assign tx_m_tready   = !b_play_active && up_ready;
  iq_unpack u_unpack (.clk(dev_clk), .rst(dev_rst_q), .chan_mask(d_tx_mask), .time_now(time_now),
                      .data(dac_src), .ready(up_ready_1), .bus(dac_bus_1));
  // TX.INTERP: host-rate words through x2/x4/x8 halfbands (DDR3 playback too)
  tx_interp u_interp (.clk(dev_clk), .rst(dev_rst_q), .log2d(d_tx_interp), .chan_mask(d_tx_mask),
                      .time_now(time_now), .word(dac_src), .ready(up_ready_i), .bus(dac_bus_i));
  assign up_ready = (d_tx_interp != 2'd0) ? up_ready_i : up_ready_1;
  // registered before the DAC TPL (timing; counted in tx_lat)
  reg  [127:0] dac_bus_q = 128'd0;
  always @(posedge dev_clk) dac_bus_q <= (d_tx_interp != 2'd0) ? dac_bus_i : dac_bus_1;
  assign dac_bus  = dac_bus_q;
  assign dac_data_0 = {dac_bus[79:64],   dac_bus[15:0]};    // I0
  assign dac_data_1 = {dac_bus[95:80],   dac_bus[31:16]};   // Q0
  assign dac_data_2 = {dac_bus[111:96],  dac_bus[47:32]};   // I1
  assign dac_data_3 = {dac_bus[127:112], dac_bus[63:48]};   // Q1

  // ================================================================ ORx: source select + channel pack
  // ORX.SRC: 0 JESD, 1 ramp (I = t, Q = ~t, both channels), 2 digital Tx loopback, 3 DDR3 readback
  wire [127:0] adc_bus = {adc_data_3[31:16], adc_data_2[31:16], adc_data_1[31:16], adc_data_0[31:16],
                          adc_data_3[15:0],  adc_data_2[15:0],  adc_data_1[15:0],  adc_data_0[15:0]};
  wire [15:0]  t0 = time_now[15:0];
  wire [15:0]  t1 = time_now[15:0] + 16'd1;
  wire [127:0] ramp_bus = {~t1, t1, ~t1, t1, ~t0, t0, ~t0, t0};
  reg  [127:0] orx_bus;
  reg  [63:0]  orx_bus_t;
  always @(posedge dev_clk) begin
    case (d_orx_src)
      2'd1:    orx_bus <= ramp_bus;
      2'd2:    orx_bus <= dac_bus;
      default: orx_bus <= adc_bus;
    endcase
    orx_bus_t <= time_now;
  end
  wire [127:0] pk_data_1, pk_data_d;
  wire         pk_valid_1, pk_valid_d;
  wire [63:0]  pk_t_1, pk_t_d;
  iq_pack u_pack (.clk(dev_clk), .rst(dev_rst_q), .chan_mask(d_orx_mask), .bus(orx_bus), .bus_t(orx_bus_t),
                  .data(pk_data_1), .valid(pk_valid_1), .data_t(pk_t_1));
  // ORX.DECIM: /2 /4 /8 halfbands on slot 0, for the stream and DDR3 capture alike
  orx_decim u_decim (.clk(dev_clk), .rst(dev_rst_q), .log2d(d_orx_decim), .bus(orx_bus), .bus_t(orx_bus_t),
                     .data(pk_data_d), .valid(pk_valid_d), .data_t(pk_t_d));
  wire         decim_on = (d_orx_decim != 2'd0);
  assign pk_data  = decim_on ? pk_data_d  : pk_data_1;
  assign pk_valid = decim_on ? pk_valid_d : pk_valid_1;
  assign pk_t     = decim_on ? pk_t_d     : pk_t_1;
  wire [1:0] orx_mask_eff = decim_on ? 2'b01 : d_orx_mask;
  wire one_ch = (orx_mask_eff != 2'b11);
  // one register stage between the ORx sources and the packetizer / DDR3 capture (timing); the
  // timestamps travel with the data, so nothing downstream sees the extra clock
  always @(posedge dev_clk) begin
    pk_data_r  <= pk_data;
    pk_valid_r <= pk_valid && !dev_rst_q;
    pk_t_r     <= pk_t;
    pk_tn_r    <= pk_t + ((one_ch && !decim_on) ? 64'd2 : 64'd0);
  end

  // ================================================================ ORx packetizer (dev -> pkt)
  // DDR3 readback (BURST.CTRL.READBACK, or ORX.SRC = 3 for the same data) borrows the packetizer:
  // the capture is replayed as a finite stream stamped from the capture start time, with EOB.
  wire        pz_done, pz_running, pz_room, pz_ovf_p;
  wire [31:0] pz_lost;
  reg         rb_en;
  wire [31:0] rb_words = d_b_orx_len >> 4;
  wire [63:0] rb_samps = one_ch ? {30'd0, rb_words, 2'b00} : {31'd0, rb_words, 1'b0};   // host samples
  always @(posedge dev_clk) begin
    if (dev_rst_q || c_abort) rb_en <= 1'b0;
    else if (c_readback && !orx_en_reg) rb_en <= 1'b1;
    else if (rb_en && pz_done && !b_rb_active) rb_en <= 1'b0;
  end
  // registered (timing: packetizer state -> burst engine FSM was a 14-level dev_clk path); has_room
  // already keeps a 16-word margin, so one more clock of latency cannot overfill the FIFO
  reg b_rb_room_q = 1'b0;
  always @(posedge dev_clk) b_rb_room_q <= rb_en && pz_running && pz_room && !dev_rst_q;
  assign b_rb_room = b_rb_room_q;

  wire [127:0] pz_m_tdata;
  wire         pz_m_tvalid, pz_m_tready, pz_m_tlast;
  wire [31:0]  pz_level;
  orx_packetizer #(.FIFO_WORDS(ORX_FIFO_WORDS)) u_pz (
    .clk(dev_clk), .rst(dev_rst_q), .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .enable(rb_en || orx_en_reg), .flush(c_orx_flush), .timed(rb_en ? 1'b0 : d_orx_timed),
    .start_time(d_orx_start), .num_samps(rb_en ? rb_samps : d_orx_nsamp), .chan_mask(orx_mask_eff),
    .fmt_sc12(d_orx_sc12), .pkt_bytes(d_orx_pkt_bytes), .tpw_log2(d_orx_decim),
    .time_now(rb_en ? b_cap_time : pk_tn_r),
    .s_time(rb_en ? b_cap_time : pk_t_r),
    .s_data(rb_en ? b_rb_tdata : pk_data_r), .s_valid(rb_en ? b_rb_tvalid : pk_valid_r),
    .m_axis_tdata(pz_m_tdata), .m_axis_tvalid(pz_m_tvalid), .m_axis_tready(pz_m_tready),
    .m_axis_tlast(pz_m_tlast), .running(pz_running), .done(pz_done), .ovf_pulse(pz_ovf_p), .lost_samps(pz_lost),
    .fifo_level_bytes(pz_level), .has_room(pz_room));

  // ================================================================ TDD (dev_clk)
  tdd_ctrl #(.SPC(2)) u_tdd (
    .clk(dev_clk), .rst(dev_rst_q), .enable(d_tdd_ctrl[0]), .sync_pps(d_tdd_ctrl[1]), .pps(pps),
    .frame_len(d_tdd_frame), .tx_on(d_tdd_tx_on), .tx_off(d_tdd_tx_off), .orx_on(d_tdd_orx_on),
    .orx_off(d_tdd_orx_off), .pa_on(d_tdd_pa_on), .pa_off(d_tdd_pa_off), .lna_on(d_tdd_lna_on),
    .lna_off(d_tdd_lna_off), .gpio_out(d_tdd_gpio), .gpio_pol(d_tdd_pol), .tx_win(), .orx_win(),
    .pins(tdd_pins));

  // ================================================================ dev -> pkt status
  cdc_snapshot #(.W(64)) u_s_time (.src_clk(dev_clk), .d(time_now),  .dst_clk(pkt_clk), .q(p_time_now));
  cdc_snapshot #(.W(64)) u_s_ppsl (.src_clk(dev_clk), .d(pps_last),  .dst_clk(pkt_clk), .q(p_pps_last));
  cdc_snapshot #(.W(32)) u_s_ppsc (.src_clk(dev_clk), .d(pps_count), .dst_clk(pkt_clk), .q(p_pps_count));
  cdc_snapshot #(.W(32)) u_s_olvl (.src_clk(dev_clk), .d(pz_level),  .dst_clk(pkt_clk), .q(p_orx_level));
  cdc_snapshot #(.W(32)) u_s_bld  (.src_clk(dev_clk), .d(b_loaded),  .dst_clk(pkt_clk), .q(p_b_loaded));
  cdc_count #(.W(32)) u_n_uf  (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_uf_p),   .dst_clk(pkt_clk), .dst_count(p_tx_underflows));
  cdc_count #(.W(32)) u_n_lt  (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_late_p), .dst_clk(pkt_clk), .dst_count(p_tx_late));
  cdc_count #(.W(32)) u_n_eob (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_eob_p),  .dst_clk(pkt_clk), .dst_count(p_tx_eob));
  cdc_snapshot #(.W(32)) u_n_lost (.src_clk(dev_clk), .d(pz_lost), .dst_clk(pkt_clk), .q(p_orx_lost));
  cdc_count #(.W(32)) u_n_ovf (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(pz_ovf_p),  .dst_clk(pkt_clk), .dst_count(p_orx_ovf));
  cdc_count #(.W(32)) u_n_be  (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(b_err_p),   .dst_clk(pkt_clk), .dst_count(p_b_errors));
  // Tx packets consumed (credit pacing): count in dev, react to count changes in pkt
  wire [31:0] p_cons_cnt;
  cdc_count #(.W(32)) u_n_cons (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_cons_p), .dst_clk(pkt_clk), .dst_count(p_cons_cnt));
  wire [8:0] p_b_status_raw;
  cdc_bits #(.W(1+1+1+1+9)) u_st_pkt (.clk(pkt_clk),
    .d({tx_en, tx_in_burst, pz_running | rb_en, pz_done, b_status}),
    .q({p_tx_running, p_tx_in_burst, p_orx_running, p_orx_done, p_b_status_raw}));
  // BURST.STATUS right after a command: hide the previous DONE until the command has reached the
  // engine and its status has come back, so "poll until DONE" never sees a stale DONE.
  reg [6:0] b_cmd_hold;
  always @(posedge pkt_clk) begin
    if (pkt_rst) b_cmd_hold <= 0;
    else if (r_b_arm || r_b_readback || r_b_load || r_b_load_done) b_cmd_hold <= 7'd100;
    else if (b_cmd_hold != 0) b_cmd_hold <= b_cmd_hold - 1;
  end
  assign p_b_status = (b_cmd_hold != 0) ? (p_b_status_raw & ~9'h004) : p_b_status_raw;
  cdc_bits #(.W(2)) u_up (.clk(pkt_clk), .d({pcie_up, sfp_up}), .q({p_pcie_up, p_sfp_up}));

  // ================================================================ front panel (LEDs, LCD)
  // JESD-side data counted in 16-byte units in the device domain: a host-rate word to the DAC is
  // 2^INTERP JESD words; a host-rate ORx word came from 2^DECIM JESD words.
  reg  [31:0] d_tx_units = 32'd0, d_orx_units = 32'd0;
  reg  [27:0] d_hb = 28'd0;
  // (the take / valid conditions are registered first: they come from the DAC handshake, a tight path)
  reg         d_tx_take_q = 1'b0, d_orx_take_q = 1'b0;
  reg  [3:0]  d_tx_inc = 4'd1, d_orx_inc = 4'd1;
  always @(posedge dev_clk) begin
    d_hb <= d_hb + 1;
    d_tx_take_q  <= (b_play_active && up_ready) || tx_word_p;
    d_orx_take_q <= pk_valid_r && pz_running && !rb_en;
    d_tx_inc  <= 4'd1 << d_tx_interp;
    d_orx_inc <= 4'd1 << d_orx_decim;
    if (d_tx_take_q)  d_tx_units  <= d_tx_units  + d_tx_inc;
    if (d_orx_take_q) d_orx_units <= d_orx_units + d_orx_inc;
  end
  wire [31:0] p_tx_units, p_orx_units;
  cdc_snapshot #(.W(64)) u_s_units (.src_clk(dev_clk), .d({d_tx_units, d_orx_units}), .dst_clk(pkt_clk),
                                    .q({p_tx_units, p_orx_units}));
  status_panel #(.CLK_HZ(PANEL_CLK_HZ)) u_panel (
    .clk(pkt_clk), .rst(pkt_rst),
    .tx_sync_a(jesd_tx_sync), .orx_sync_a(jesd_orx_sync), .btn_clear_a(panel_btn), .dev_hb_a(d_hb[27]),
    .pcie_up(p_pcie_up), .sfp_up(p_sfp_up), .tx_units(p_tx_units), .orx_units(p_orx_units),
    .tx_underflows(p_tx_underflows), .tx_late(p_tx_late), .tx_seqerr(p_tx_seqerr),
    .orx_overflows(p_orx_ovf), .err_clear(r_panel_clr),
    .led(panel_led), .lcd(panel_lcd), .errors(p_panel_err), .tx_rate(p_panel_tx_rate), .orx_rate(p_panel_orx_rate));
  assign panel_led_fw = r_panel_ctrl[0];
  assign panel_lcd_fw = r_panel_ctrl[1];

  // ================================================================ credits + ORx/credit merge (pkt_clk)
  reg  [31:0] p_cons_seen;
  reg         p_consumed;
  always @(posedge pkt_clk) begin
    p_consumed <= 1'b0;
    if (pkt_rst) p_cons_seen <= 0;
    else if (p_cons_seen != p_cons_cnt) begin p_cons_seen <= p_cons_seen + 1; p_consumed <= 1'b1; end
  end
  wire [127:0] cr_tdata;
  wire         cr_tvalid, cr_tready, cr_tlast;
  credit_gen #(.KEEPALIVE_CYCLES(CREDIT_KEEPALIVE)) u_credit (
    .clk(pkt_clk), .rst(pkt_rst), .enable(r_tx_enable && p_xport_active == 2'd2),
    .interval(r_credit_interval), .consumed(p_consumed), .last_seq(p_tx_last_seq), .fifo_level(p_tx_level),
    .fifo_size(p_tx_size), .m_axis_tdata(cr_tdata), .m_axis_tvalid(cr_tvalid), .m_axis_tready(cr_tready),
    .m_axis_tlast(cr_tlast));

  wire [127:0] eng_tx_tdata;
  wire         eng_tx_tvalid, eng_tx_tready, eng_tx_tlast;
  axis_arb_mux #(.S_COUNT(2), .DATA_WIDTH(128), .KEEP_ENABLE(0), .USER_ENABLE(0), .LAST_ENABLE(1),
                 .ARB_TYPE_ROUND_ROBIN(0), .ARB_LSB_HIGH_PRIORITY(1)) u_merge (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata({pz_m_tdata, cr_tdata}), .s_axis_tkeep(32'hFFFFFFFF), .s_axis_tvalid({pz_m_tvalid, cr_tvalid}),
    .s_axis_tready({pz_m_tready, cr_tready}), .s_axis_tlast({pz_m_tlast, cr_tlast}), .s_axis_tid(16'd0),
    .s_axis_tdest(16'd0), .s_axis_tuser(2'd0),
    .m_axis_tdata(eng_tx_tdata), .m_axis_tkeep(), .m_axis_tvalid(eng_tx_tvalid), .m_axis_tready(eng_tx_tready),
    .m_axis_tlast(eng_tx_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());

  // ================================================================ transport selection (pkt_clk)
  wire [127:0] pcie_rx_tdata, pcie_tx_tdata, sfp_rx_tdata, sfp_tx_tdata;
  wire         pcie_rx_tvalid, pcie_rx_tready, pcie_rx_tlast, pcie_tx_tvalid, pcie_tx_tready, pcie_tx_tlast;
  wire         sfp_rx_tvalid, sfp_rx_tready, sfp_rx_tlast, sfp_tx_tvalid, sfp_tx_tready, sfp_tx_tlast;
  transport_mux u_xmux (
    .clk(pkt_clk), .rst(pkt_rst), .sel_req(r_xport_sel),
    .engines_idle(!r_tx_enable && !r_orx_enable && !p_orx_running && !p_b_status[4]),
    .active(p_xport_active), .drop_pulse(),
    .eng_rx_tdata(eng_rx_tdata), .eng_rx_tvalid(eng_rx_tvalid), .eng_rx_tready(eng_rx_tready),
    .eng_rx_tlast(eng_rx_tlast),
    .eng_tx_tdata(eng_tx_tdata), .eng_tx_tvalid(eng_tx_tvalid), .eng_tx_tready(eng_tx_tready),
    .eng_tx_tlast(eng_tx_tlast),
    .pcie_rx_tdata(pcie_rx_tdata), .pcie_rx_tvalid(pcie_rx_tvalid), .pcie_rx_tready(pcie_rx_tready),
    .pcie_rx_tlast(pcie_rx_tlast),
    .pcie_tx_tdata(pcie_tx_tdata), .pcie_tx_tvalid(pcie_tx_tvalid), .pcie_tx_tready(pcie_tx_tready),
    .pcie_tx_tlast(pcie_tx_tlast),
    .sfp_rx_tdata(sfp_rx_tdata), .sfp_rx_tvalid(sfp_rx_tvalid), .sfp_rx_tready(sfp_rx_tready),
    .sfp_rx_tlast(sfp_rx_tlast),
    .sfp_tx_tdata(sfp_tx_tdata), .sfp_tx_tvalid(sfp_tx_tvalid), .sfp_tx_tready(sfp_tx_tready),
    .sfp_tx_tlast(sfp_tx_tlast));

  // ================================================================ PCIe stream clock crossing
  wire [12:0] c2h_depth;
  axis_async_fifo #(.DEPTH(4096), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0),
                    .FRAME_FIFO(0)) u_h2c (
    .s_clk(pcie_clk), .s_rst(pcie_rst), .s_axis_tdata(s_h2c_tdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(s_h2c_tvalid), .s_axis_tready(s_h2c_tready), .s_axis_tlast(s_h2c_tlast),
    .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(pkt_clk), .m_rst(pkt_rst), .m_axis_tdata(pcie_rx_tdata), .m_axis_tkeep(), .m_axis_tvalid(pcie_rx_tvalid),
    .m_axis_tready(pcie_rx_tready), .m_axis_tlast(pcie_rx_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  axis_async_fifo #(.DEPTH(4096), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0),
                    .FRAME_FIFO(0)) u_c2h (   // s side in pkt_clk: its depth is the C2H level
    .s_clk(pkt_clk), .s_rst(pkt_rst), .s_axis_tdata(pcie_tx_tdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(pcie_tx_tvalid), .s_axis_tready(pcie_tx_tready), .s_axis_tlast(pcie_tx_tlast),
    .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(pcie_clk), .m_rst(pcie_rst), .m_axis_tdata(m_c2h_tdata), .m_axis_tkeep(), .m_axis_tvalid(m_c2h_tvalid),
    .m_axis_tready(m_c2h_tready), .m_axis_tlast(m_c2h_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(c2h_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  assign m_c2h_tkeep = 16'hFFFF;
  reg  [31:0] c2h_level_q = 32'd0;   // registered (timing: into the register read mux)
  always @(posedge pkt_clk) c2h_level_q <= {15'd0, c2h_depth, 4'd0};
  assign p_c2h_level = c2h_level_q;

  // ================================================================ 10GbE UDP transport
  wire [47:0] e_mac;
  wire [31:0] e_ip, e_mask, e_host_ip;
  wire [15:0] e_rx_port, e_tx_port;
  cdc_bits #(.W(48+32*3+32)) u_cfg_eth (.clk(eth_clk),
    .d({r_mac, r_ip, r_netmask, r_host_ip, r_host_rx_port, r_host_tx_port}),
    .q({e_mac, e_ip, e_mask, e_host_ip, e_rx_port, e_tx_port}));
  wire e_rx_p, e_tx_p, e_drop_p;
  udp_xport #(.AXI_BASE(AXI_WINDOW)) u_udp (
    .clk(eth_clk), .rst(eth_rst), .xgmii_rxd(xgmii_rxd), .xgmii_rxc(xgmii_rxc), .xgmii_txd(xgmii_txd),
    .xgmii_txc(xgmii_txc), .local_mac(e_mac), .local_ip(e_ip), .netmask(e_mask), .host_ip(e_host_ip),
    .host_rx_port(e_rx_port), .host_tx_port(e_tx_port),
    .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .s_axis_tdata(sfp_tx_tdata), .s_axis_tvalid(sfp_tx_tvalid), .s_axis_tready(sfp_tx_tready),
    .s_axis_tlast(sfp_tx_tlast),
    .m_axis_tdata(sfp_rx_tdata), .m_axis_tvalid(sfp_rx_tvalid), .m_axis_tready(sfp_rx_tready),
    .m_axis_tlast(sfp_rx_tlast),
    .m_axil_awaddr(m_axil_awaddr), .m_axil_awvalid(m_axil_awvalid), .m_axil_awready(m_axil_awready),
    .m_axil_wdata(m_axil_wdata), .m_axil_wstrb(m_axil_wstrb), .m_axil_wvalid(m_axil_wvalid),
    .m_axil_wready(m_axil_wready), .m_axil_bresp(m_axil_bresp), .m_axil_bvalid(m_axil_bvalid),
    .m_axil_bready(m_axil_bready), .m_axil_araddr(m_axil_araddr), .m_axil_arvalid(m_axil_arvalid),
    .m_axil_arready(m_axil_arready), .m_axil_rdata(m_axil_rdata), .m_axil_rresp(m_axil_rresp),
    .m_axil_rvalid(m_axil_rvalid), .m_axil_rready(m_axil_rready),
    .rx_pkt_pulse(e_rx_p), .tx_pkt_pulse(e_tx_p), .drop_pulse(e_drop_p));
  cdc_pulse u_e0 (.src_clk(eth_clk), .src_pulse(e_rx_p),   .dst_clk(pkt_clk), .dst_pulse(p_udp_rx));
  cdc_pulse u_e1 (.src_clk(eth_clk), .src_pulse(e_tx_p),   .dst_clk(pkt_clk), .dst_pulse(p_udp_tx));
  cdc_pulse u_e2 (.src_clk(eth_clk), .src_pulse(e_drop_p), .dst_clk(pkt_clk), .dst_pulse(p_udp_drop));
endmodule
`default_nettype wire
