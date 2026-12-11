// KC705 host-visible register file, 0x0000-0xFFFF of the map in docs/regmap/regmap.yaml.
// One AXI-Lite slave on the 250 MHz packet clock; the AXI interconnect in the block design gives
// the XDMA BAR, the UDP control port and the MicroBlaze the same view.
// Everything here is in pkt_clk; the core does the CDC to the device clock.
`timescale 1ns/1ps
`default_nettype none
`include "kc705_regmap.vh"
module kc705_regs #(
  parameter [31:0] FPGA_VERSION = 32'h00_01_0000,
  parameter [31:0] GIT_HASH     = 32'h0000_0000,
  parameter [31:0] BUILD_TIME   = 32'h0000_0000,
  parameter [31:0] CAPS         = 32'h0000_125F,   // 1 ORx (AD9378-2: one ORx path), 2 Tx, RESAMP|TDD|SC12|DDR3|SFP|PCIE
  parameter [31:0] DDR_SIZE     = 32'h3C00_0000,   // 960 MB for Tx + ORx regions
  parameter [31:0] TX_FIFO_BYTES = 32'd262144
) (
  input  wire        clk,
  input  wire        rst,
  // AXI-Lite slave (16-bit byte address)
  input  wire [15:0] s_axil_awaddr,
  input  wire        s_axil_awvalid,
  output reg         s_axil_awready,
  input  wire [31:0] s_axil_wdata,
  input  wire [3:0]  s_axil_wstrb,
  input  wire        s_axil_wvalid,
  output reg         s_axil_wready,
  output reg  [1:0]  s_axil_bresp,
  output reg         s_axil_bvalid,
  input  wire        s_axil_bready,
  input  wire [15:0] s_axil_araddr,
  input  wire        s_axil_arvalid,
  output reg         s_axil_arready,
  output reg  [31:0] s_axil_rdata,
  output reg  [1:0]  s_axil_rresp,
  output reg         s_axil_rvalid,
  input  wire        s_axil_rready,
  // SYS
  input  wire [56:0] dna,
  output reg  [31:0] sample_rate,
  // XPORT
  output reg  [1:0]  xport_sel,
  input  wire [1:0]  xport_active,
  input  wire        pcie_up,
  input  wire        sfp_up,
  output reg  [47:0] mac_addr,
  output reg  [31:0] ip_addr,
  output reg  [31:0] netmask,
  output reg  [31:0] host_ip,
  output reg  [15:0] host_rx_port,
  output reg  [15:0] host_tx_port,
  output reg  [31:0] credit_interval,
  output reg  [31:0] udp_payload,
  input  wire        udp_rx_pkt,      // pulses (pkt_clk)
  input  wire        udp_tx_pkt,
  input  wire        udp_drop,
  // TIME
  input  wire [63:0] time_now,        // snapshot
  output reg  [63:0] time_set,
  output reg         time_set_now,    // pulse
  output reg         time_set_pps,    // pulse
  output reg  [1:0]  pps_src,
  input  wire [31:0] pps_count,
  input  wire [63:0] pps_last,
  // TX
  output reg         tx_enable,
  output reg         tx_flush,        // pulse
  output reg  [1:0]  tx_chan_mask,
  output reg         tx_sc12,
  input  wire        tx_running,
  input  wire        tx_in_burst,
  input  wire [31:0] tx_underflows,   // free-running counts (from the device domain)
  input  wire [31:0] tx_late,
  input  wire [31:0] tx_eob_acks,
  input  wire        tx_seqerr,       // pulse
  input  wire [31:0] tx_fifo_level,
  input  wire [31:0] tx_last_seq,
  // ORX
  output reg         orx_enable,
  output reg         orx_flush,       // pulse
  output reg         orx_timed,
  output reg  [1:0]  orx_chan_mask,
  output reg         orx_sc12,
  input  wire        orx_running,
  input  wire        orx_done,
  input  wire [31:0] orx_overflows,   // free-running count
  output reg  [31:0] orx_pkt_bytes,
  output reg  [63:0] orx_start_time,
  output reg  [63:0] orx_num_samps,
  input  wire [31:0] orx_fifo_level,
  input  wire [31:0] orx_lost_samps,  // free-running count
  input  wire [31:0] c2h_level,       // bytes in the PCIe C2H FIFO
  output reg  [1:0]  orx_src,
  output reg  [1:0]  tx_interp,       // TX.INTERP.LOG2
  output reg  [1:0]  orx_decim,       // ORX.DECIM.LOG2
  // BURST
  output reg         burst_arm,       // pulses
  output reg         burst_abort,
  output reg         burst_load,
  output reg         burst_load_done,
  output reg         burst_readback,
  output reg  [2:0]  burst_mode,
  output reg  [31:0] burst_tx_base,
  output reg  [31:0] burst_tx_len,
  output reg  [31:0] burst_tx_repeat,
  output reg  [31:0] burst_orx_base,
  output reg  [31:0] burst_orx_len,
  output reg  [63:0] burst_trig_time,
  input  wire [8:0]  burst_status,    // {calib, 3'b0, loading, error, done, running, armed}
  input  wire [31:0] burst_errors,    // free-running count
  input  wire [31:0] burst_loaded_bytes,
  // TDD
  output reg  [1:0]  tdd_ctrl,
  output reg  [31:0] tdd_frame_len,
  output reg  [31:0] tdd_tx_on, tdd_tx_off, tdd_orx_on, tdd_orx_off,
  output reg  [31:0] tdd_pa_on, tdd_pa_off, tdd_lna_on, tdd_lna_off,
  output reg  [31:0] tdd_gpio_out,
  output reg  [31:0] tdd_gpio_pol,
  // MBOX
  output reg         mbox_irq,        // pulse on DOORBELL write
  // PANEL
  output reg  [1:0]  panel_ctrl,      // {LCD_FW, LED_FW}
  output reg         panel_err_clr,   // pulse on ERRORS write
  input  wire [6:0]  panel_errors,
  input  wire [31:0] panel_tx_rate,
  input  wire [31:0] panel_orx_rate,
  input  wire [7:0]  panel_leds
);
  // ORx channel slots that exist (SYS.CAPS.NUM_ORX); the AD9378-2 streams one ORx path at a time
  localparam [1:0] ORX_MASK_VALID = (CAPS[15:12] >= 4'd2) ? 2'b11 : 2'b01;
  // ------------------------------------------------------------------ write channel
  reg [15:0] aw_addr;
  reg        aw_have, w_have;
  reg [31:0] w_data;
  reg [3:0]  w_strb;
  wire       do_write = aw_have && w_have && !s_axil_bvalid;

  // ------------------------------------------------------------------ storage
  reg  [31:0] scratch, radio_state, fw_heartbeat;
  reg  [31:0] mac_lo_w, time_set_hi_w, start_hi_w, nsamp_hi_w, trig_hi_w;
  reg  [31:0] cnt_rx, cnt_tx, cnt_drop, cnt_seqerr;
  reg  [31:0] base_underflows, base_late, base_overflows, base_burst_err;   // "rc" = remember value at clear
  reg  [31:0] base_lost;
  // FIFO high-water marks (rc: a write restarts them from the current level)
  reg  [31:0] orx_hwm = 32'd0, c2h_hwm = 32'd0;
  reg         orx_hwm_clr = 1'b0, c2h_hwm_clr = 1'b0;
  always @(posedge clk) begin
    orx_hwm <= (orx_hwm_clr || orx_fifo_level > orx_hwm) ? orx_fifo_level : orx_hwm;
    c2h_hwm <= (c2h_hwm_clr || c2h_level > c2h_hwm) ? c2h_level : c2h_hwm;
  end
  reg  [31:0] spec_ctrl, spec_log2, spec_avg, spec_window;
  reg  [31:0] mbox_doorbell, mbox_resp_status, mbox_lock;
  reg  [31:0] mbox_ram [0:1019];     // 0x000-0xFEF

  wire [3:0]  blk  = aw_addr[15:12];
  wire [11:0] off  = aw_addr[11:0];

  // apply byte strobes to a 32-bit register
  function [31:0] wmask(input [31:0] old, input [31:0] nw, input [3:0] st);
    integer i;
    begin
      for (i = 0; i < 4; i = i + 1)
        wmask[8*i +: 8] = st[i] ? nw[8*i +: 8] : old[8*i +: 8];
    end
  endfunction

  always @(posedge clk) begin
    // self-clearing pulses
    time_set_now <= 1'b0; time_set_pps <= 1'b0;
    tx_flush <= 1'b0; orx_flush <= 1'b0;
    burst_arm <= 1'b0; burst_abort <= 1'b0; burst_load <= 1'b0; burst_load_done <= 1'b0; burst_readback <= 1'b0;
    mbox_irq <= 1'b0;
    panel_err_clr <= 1'b0;
    orx_hwm_clr <= 1'b0; c2h_hwm_clr <= 1'b0;

    if (udp_rx_pkt) cnt_rx <= cnt_rx + 1;
    if (udp_tx_pkt) cnt_tx <= cnt_tx + 1;
    if (udp_drop)   cnt_drop <= cnt_drop + 1;
    if (tx_seqerr)  cnt_seqerr <= cnt_seqerr + 1;

    if (rst) begin
      scratch <= 0; radio_state <= 0; fw_heartbeat <= 0; sample_rate <= 32'd491520000;
      xport_sel <= 0; mac_addr <= 48'h02_0A_35_00_07_05; mac_lo_w <= 0;
      ip_addr <= `KC705_XPORT_IP_ADDR_RST; netmask <= `KC705_XPORT_NETMASK_RST;
      host_ip <= 0; host_rx_port <= 16'd49707; host_tx_port <= 16'd49708;
      credit_interval <= `KC705_XPORT_CREDIT_INTERVAL_RST; udp_payload <= `KC705_XPORT_UDP_PAYLOAD_RST;
      cnt_rx <= 0; cnt_tx <= 0; cnt_drop <= 0; cnt_seqerr <= 0;
      time_set <= 0; time_set_hi_w <= 0; pps_src <= 0;
      tx_enable <= 0; tx_chan_mask <= 2'b11; tx_sc12 <= 0;
      orx_enable <= 0; orx_timed <= 0; orx_chan_mask <= ORX_MASK_VALID; orx_sc12 <= 0;
      orx_pkt_bytes <= `KC705_ORX_PKT_BYTES_RST; orx_start_time <= 0; start_hi_w <= 0;
      orx_num_samps <= 0; nsamp_hi_w <= 0; orx_src <= 0; tx_interp <= 0; orx_decim <= 0;
      base_underflows <= 0; base_late <= 0; base_overflows <= 0; base_burst_err <= 0; base_lost <= 0;
      burst_mode <= 0; burst_tx_base <= 0; burst_tx_len <= 0; burst_tx_repeat <= 0;
      burst_orx_base <= 32'h1E00_0000; burst_orx_len <= 0; burst_trig_time <= 0; trig_hi_w <= 0;
      tdd_ctrl <= 0; tdd_frame_len <= 0; tdd_tx_on <= 0; tdd_tx_off <= 0; tdd_orx_on <= 0; tdd_orx_off <= 0;
      tdd_pa_on <= 0; tdd_pa_off <= 0; tdd_lna_on <= 0; tdd_lna_off <= 0; tdd_gpio_out <= 0; tdd_gpio_pol <= 0;
      spec_ctrl <= 0; spec_log2 <= 32'd12; spec_avg <= 32'd16; spec_window <= 0;
      mbox_doorbell <= 0; mbox_resp_status <= 0; mbox_lock <= 0;
      panel_ctrl <= 0;
    end else if (do_write) begin
      case (blk)
        4'h0: case (off)
          `KC705_SYS_SCRATCH:      scratch      <= wmask(scratch, w_data, w_strb);
          `KC705_SYS_SAMPLE_RATE:  sample_rate  <= wmask(sample_rate, w_data, w_strb);
          `KC705_SYS_RADIO_STATE:  radio_state  <= wmask(radio_state, w_data, w_strb);
          `KC705_SYS_FW_HEARTBEAT: fw_heartbeat <= wmask(fw_heartbeat, w_data, w_strb);
          default: ;
        endcase
        4'h1: case (off)
          `KC705_XPORT_SEL:             xport_sel <= w_data[1:0];
          `KC705_XPORT_MAC_LO:          mac_addr[31:0] <= w_data;
          `KC705_XPORT_MAC_HI:          mac_addr[47:32] <= w_data[15:0];
          `KC705_XPORT_IP_ADDR:         ip_addr <= w_data;
          `KC705_XPORT_NETMASK:         netmask <= w_data;
          `KC705_XPORT_HOST_IP:         host_ip <= w_data;
          `KC705_XPORT_HOST_RX_PORT:    host_rx_port <= w_data[15:0];
          `KC705_XPORT_HOST_TX_PORT:    host_tx_port <= w_data[15:0];
          `KC705_XPORT_CREDIT_INTERVAL: credit_interval <= w_data;
          `KC705_XPORT_UDP_PAYLOAD:     udp_payload <= {w_data[31:4], 4'd0};
          `KC705_XPORT_DROPS:           cnt_drop <= 0;
          `KC705_XPORT_C2H_HWM:         c2h_hwm_clr <= 1'b1;
          default: ;
        endcase
        4'h2: case (off)
          `KC705_TIME_SET_LO: time_set <= {time_set_hi_w, w_data};
          `KC705_TIME_SET_HI: time_set_hi_w <= w_data;
          `KC705_TIME_CTRL: begin time_set_now <= w_data[0]; time_set_pps <= w_data[1]; end
          `KC705_TIME_CFG:  pps_src <= w_data[1:0];
          default: ;
        endcase
        4'h3: case (off)
          `KC705_TX_CTRL: begin tx_enable <= w_data[0]; tx_flush <= w_data[1]; end
          `KC705_TX_CHAN_MASK: tx_chan_mask <= w_data[1:0];
          `KC705_TX_FORMAT:    tx_sc12 <= w_data[0];
          `KC705_TX_INTERP:    tx_interp <= CAPS[6] ? w_data[1:0] : 2'd0;
          `KC705_TX_UNDERFLOWS: base_underflows <= tx_underflows;
          `KC705_TX_LATE:       base_late <= tx_late;
          `KC705_TX_SEQ_ERRS:   cnt_seqerr <= 0;
          default: ;
        endcase
        4'h4: case (off)
          `KC705_ORX_CTRL: begin orx_enable <= w_data[0]; orx_flush <= w_data[1]; orx_timed <= w_data[2]; end
          `KC705_ORX_CHAN_MASK:     orx_chan_mask <= w_data[1:0] & ORX_MASK_VALID;
          `KC705_ORX_FORMAT:        orx_sc12 <= w_data[0];
          `KC705_ORX_OVERFLOWS:     base_overflows <= orx_overflows;
          `KC705_ORX_LOST_SAMPS:    base_lost <= orx_lost_samps;
          `KC705_ORX_FIFO_HWM:      orx_hwm_clr <= 1'b1;
          `KC705_ORX_PKT_BYTES:     orx_pkt_bytes <= {w_data[31:4], 4'd0};
          `KC705_ORX_START_TIME_LO: orx_start_time <= {start_hi_w, w_data};
          `KC705_ORX_START_TIME_HI: start_hi_w <= w_data;
          `KC705_ORX_NUM_SAMPS_LO:  orx_num_samps <= {nsamp_hi_w, w_data};
          `KC705_ORX_NUM_SAMPS_HI:  nsamp_hi_w <= w_data;
          `KC705_ORX_SRC:           orx_src <= w_data[1:0];
          `KC705_ORX_DECIM:         orx_decim <= CAPS[6] ? w_data[1:0] : 2'd0;
          default: ;
        endcase
        4'h5: case (off)
          `KC705_BURST_CTRL: begin
            burst_arm <= w_data[0]; burst_abort <= w_data[1]; burst_load <= w_data[2];
            burst_load_done <= w_data[3]; burst_readback <= w_data[4];
          end
          `KC705_BURST_MODE:         burst_mode <= w_data[2:0];
          `KC705_BURST_TX_BASE:      burst_tx_base <= {w_data[31:6], 6'd0};
          `KC705_BURST_TX_LEN:       burst_tx_len <= {w_data[31:6], 6'd0};   // whole 64-byte DDR3 beats
          `KC705_BURST_TX_REPEAT:    burst_tx_repeat <= w_data;
          `KC705_BURST_ORX_BASE:     burst_orx_base <= {w_data[31:6], 6'd0};
          `KC705_BURST_ORX_LEN:      burst_orx_len <= {w_data[31:6], 6'd0};
          `KC705_BURST_TRIG_TIME_LO: burst_trig_time <= {trig_hi_w, w_data};
          `KC705_BURST_TRIG_TIME_HI: trig_hi_w <= w_data;
          `KC705_BURST_ERR_COUNT:    base_burst_err <= burst_errors;
          default: ;
        endcase
        4'h6: case (off)
          `KC705_TDD_CTRL:      tdd_ctrl <= w_data[1:0];
          `KC705_TDD_FRAME_LEN: tdd_frame_len <= w_data;
          `KC705_TDD_TX_ON:     tdd_tx_on <= w_data;
          `KC705_TDD_TX_OFF:    tdd_tx_off <= w_data;
          `KC705_TDD_ORX_ON:    tdd_orx_on <= w_data;
          `KC705_TDD_ORX_OFF:   tdd_orx_off <= w_data;
          `KC705_TDD_PA_ON:     tdd_pa_on <= w_data;
          `KC705_TDD_PA_OFF:    tdd_pa_off <= w_data;
          `KC705_TDD_LNA_ON:    tdd_lna_on <= w_data;
          `KC705_TDD_LNA_OFF:   tdd_lna_off <= w_data;
          `KC705_TDD_GPIO_OUT:  tdd_gpio_out <= w_data;
          `KC705_TDD_GPIO_POL:  tdd_gpio_pol <= w_data;
          default: ;
        endcase
        4'h7: case (off)
          `KC705_SPEC_CTRL:     spec_ctrl <= w_data;
          `KC705_SPEC_FFT_LOG2: spec_log2 <= w_data;
          `KC705_SPEC_AVG:      spec_avg <= w_data;
          `KC705_SPEC_WINDOW:   spec_window <= w_data;
          default: ;
        endcase
        4'h8: case (off)
          `KC705_MBOX_DOORBELL:    begin mbox_doorbell <= w_data; mbox_irq <= 1'b1; end
          `KC705_MBOX_RESP_STATUS: mbox_resp_status <= w_data;
          `KC705_MBOX_LOCK:        mbox_lock <= w_data;
          default: ;
        endcase
        4'h9: case (off)
          `KC705_PANEL_CTRL:   panel_ctrl <= w_data[1:0];
          `KC705_PANEL_ERRORS: panel_err_clr <= 1'b1;
          default: ;
        endcase
        default: ;
      endcase
    end
  end

  // mailbox RAM: separate always block so it maps to block RAM
  wire ram_we = do_write && blk == 4'h8 && off < 12'hFF0;
  always @(posedge clk) begin
    if (ram_we) mbox_ram[off[11:2]] <= wmask(mbox_ram[off[11:2]], w_data, w_strb);
  end

  // AXI write handshake
  always @(posedge clk) begin
    if (rst) begin
      aw_have <= 0; w_have <= 0;
      s_axil_awready <= 0; s_axil_wready <= 0; s_axil_bvalid <= 0; s_axil_bresp <= 0;
    end else begin
      s_axil_awready <= !aw_have && !s_axil_awready;
      s_axil_wready  <= !w_have && !s_axil_wready;
      if (s_axil_awvalid && s_axil_awready) begin aw_addr <= {s_axil_awaddr[15:2], 2'b00}; aw_have <= 1; s_axil_awready <= 0; end
      if (s_axil_wvalid && s_axil_wready) begin w_data <= s_axil_wdata; w_strb <= s_axil_wstrb; w_have <= 1; s_axil_wready <= 0; end
      if (do_write) begin
        aw_have <= 0; w_have <= 0;
        s_axil_bvalid <= 1;
      end
      if (s_axil_bvalid && s_axil_bready) s_axil_bvalid <= 0;
    end
  end

  // ------------------------------------------------------------------ read channel
  reg  [15:0] ar_addr;
  reg  [1:0]  rstage;
  reg  [31:0] rd_mux, rd_ram;
  reg  [31:0] now_hi_l, ppsl_hi_l;
  wire [3:0]  rblk = ar_addr[15:12];
  wire [11:0] roff = ar_addr[11:0];

  always @(posedge clk) rd_ram <= mbox_ram[roff[11:2]];
  // read mux registered (timing): sampled in stage 1, together with the _HI latches below
  reg  [31:0] rd_mux_q;
  always @(posedge clk) rd_mux_q <= rd_mux;

  always @(*) begin
    rd_mux = 32'd0;
    case (rblk)
      4'h0: case (roff)
        `KC705_SYS_BLOCK_ID:      rd_mux = `KC705_SYS_BLOCK_ID_RST;
        `KC705_SYS_DEVICE_ID:     rd_mux = `KC705_SYS_DEVICE_ID_RST;
        `KC705_SYS_FPGA_VERSION:  rd_mux = FPGA_VERSION;
        `KC705_SYS_GIT_HASH:      rd_mux = GIT_HASH;
        `KC705_SYS_BUILD_TIME:    rd_mux = BUILD_TIME;
        `KC705_SYS_PROTO_VERSION: rd_mux = `KC705_SYS_PROTO_VERSION_RST;
        `KC705_SYS_SCRATCH:       rd_mux = scratch;
        `KC705_SYS_CAPS:          rd_mux = CAPS;
        `KC705_SYS_DNA_LO:        rd_mux = dna[31:0];
        `KC705_SYS_DNA_HI:        rd_mux = {7'd0, dna[56:32]};
        `KC705_SYS_SAMPLE_RATE:   rd_mux = sample_rate;
        `KC705_SYS_RADIO_STATE:   rd_mux = radio_state;
        `KC705_SYS_FW_HEARTBEAT:  rd_mux = fw_heartbeat;
        default: ;
      endcase
      4'h1: case (roff)
        `KC705_XPORT_BLOCK_ID:        rd_mux = `KC705_XPORT_BLOCK_ID_RST;
        `KC705_XPORT_SEL:             rd_mux = {30'd0, xport_sel};
        `KC705_XPORT_STATUS:          rd_mux = {26'd0, xport_active, 1'b0, (tx_running | orx_running), sfp_up, pcie_up};
        `KC705_XPORT_MAC_LO:          rd_mux = mac_addr[31:0];
        `KC705_XPORT_MAC_HI:          rd_mux = {16'd0, mac_addr[47:32]};
        `KC705_XPORT_IP_ADDR:         rd_mux = ip_addr;
        `KC705_XPORT_NETMASK:         rd_mux = netmask;
        `KC705_XPORT_HOST_IP:         rd_mux = host_ip;
        `KC705_XPORT_HOST_RX_PORT:    rd_mux = {16'd0, host_rx_port};
        `KC705_XPORT_HOST_TX_PORT:    rd_mux = {16'd0, host_tx_port};
        `KC705_XPORT_CREDIT_INTERVAL: rd_mux = credit_interval;
        `KC705_XPORT_UDP_PAYLOAD:     rd_mux = udp_payload;
        `KC705_XPORT_RX_PKTS:         rd_mux = cnt_rx;
        `KC705_XPORT_TX_PKTS:         rd_mux = cnt_tx;
        `KC705_XPORT_DROPS:           rd_mux = cnt_drop;
        `KC705_XPORT_C2H_LEVEL:       rd_mux = c2h_level;
        `KC705_XPORT_C2H_HWM:         rd_mux = c2h_hwm;
        default: ;
      endcase
      4'h2: case (roff)
        `KC705_TIME_BLOCK_ID:    rd_mux = `KC705_TIME_BLOCK_ID_RST;
        `KC705_TIME_NOW_LO:      rd_mux = time_now[31:0];
        `KC705_TIME_NOW_HI:      rd_mux = now_hi_l;
        `KC705_TIME_SET_LO:      rd_mux = time_set[31:0];
        `KC705_TIME_SET_HI:      rd_mux = time_set_hi_w;
        `KC705_TIME_CFG:         rd_mux = {30'd0, pps_src};
        `KC705_TIME_PPS_COUNT:   rd_mux = pps_count;
        `KC705_TIME_PPS_LAST_LO: rd_mux = pps_last[31:0];
        `KC705_TIME_PPS_LAST_HI: rd_mux = ppsl_hi_l;
        default: ;
      endcase
      4'h3: case (roff)
        `KC705_TX_BLOCK_ID:   rd_mux = `KC705_TX_BLOCK_ID_RST;
        `KC705_TX_CTRL:       rd_mux = {31'd0, tx_enable};
        `KC705_TX_CHAN_MASK:  rd_mux = {30'd0, tx_chan_mask};
        `KC705_TX_FORMAT:     rd_mux = {31'd0, tx_sc12};
        `KC705_TX_STATUS:     rd_mux = {30'd0, tx_in_burst, tx_running};
        `KC705_TX_UNDERFLOWS: rd_mux = tx_underflows - base_underflows;
        `KC705_TX_LATE:       rd_mux = tx_late - base_late;
        `KC705_TX_EOB_ACKS:   rd_mux = tx_eob_acks;
        `KC705_TX_SEQ_ERRS:   rd_mux = cnt_seqerr;
        `KC705_TX_FIFO_LEVEL: rd_mux = tx_fifo_level;
        `KC705_TX_FIFO_SIZE:  rd_mux = TX_FIFO_BYTES;
        `KC705_TX_LAST_SEQ:   rd_mux = tx_last_seq;
        `KC705_TX_INTERP:     rd_mux = {30'd0, tx_interp};
        default: ;
      endcase
      4'h4: case (roff)
        `KC705_ORX_BLOCK_ID:      rd_mux = `KC705_ORX_BLOCK_ID_RST;
        `KC705_ORX_CTRL:          rd_mux = {29'd0, orx_timed, 1'b0, orx_enable};
        `KC705_ORX_CHAN_MASK:     rd_mux = {30'd0, orx_chan_mask};
        `KC705_ORX_FORMAT:        rd_mux = {31'd0, orx_sc12};
        `KC705_ORX_STATUS:        rd_mux = {29'd0, (orx_overflows != base_overflows), orx_done, orx_running};
        `KC705_ORX_OVERFLOWS:     rd_mux = orx_overflows - base_overflows;
        `KC705_ORX_PKT_BYTES:     rd_mux = orx_pkt_bytes;
        `KC705_ORX_START_TIME_LO: rd_mux = orx_start_time[31:0];
        `KC705_ORX_START_TIME_HI: rd_mux = start_hi_w;
        `KC705_ORX_NUM_SAMPS_LO:  rd_mux = orx_num_samps[31:0];
        `KC705_ORX_NUM_SAMPS_HI:  rd_mux = nsamp_hi_w;
        `KC705_ORX_FIFO_LEVEL:    rd_mux = orx_fifo_level;
        `KC705_ORX_SRC:           rd_mux = {30'd0, orx_src};
        `KC705_ORX_DECIM:         rd_mux = {30'd0, orx_decim};
        `KC705_ORX_LOST_SAMPS:    rd_mux = orx_lost_samps - base_lost;
        `KC705_ORX_FIFO_HWM:      rd_mux = orx_hwm;
        default: ;
      endcase
      4'h5: case (roff)
        `KC705_BURST_BLOCK_ID:     rd_mux = `KC705_BURST_BLOCK_ID_RST;
        `KC705_BURST_MODE:         rd_mux = {29'd0, burst_mode};
        `KC705_BURST_TX_BASE:      rd_mux = burst_tx_base;
        `KC705_BURST_TX_LEN:       rd_mux = burst_tx_len;
        `KC705_BURST_TX_REPEAT:    rd_mux = burst_tx_repeat;
        `KC705_BURST_ORX_BASE:     rd_mux = burst_orx_base;
        `KC705_BURST_ORX_LEN:      rd_mux = burst_orx_len;
        `KC705_BURST_TRIG_TIME_LO: rd_mux = burst_trig_time[31:0];
        `KC705_BURST_TRIG_TIME_HI: rd_mux = trig_hi_w;
        `KC705_BURST_STATUS:       rd_mux = {23'd0, burst_status};
        `KC705_BURST_ERR_COUNT:    rd_mux = burst_errors - base_burst_err;
        `KC705_BURST_LOADED_BYTES: rd_mux = burst_loaded_bytes;
        `KC705_BURST_DDR_SIZE:     rd_mux = DDR_SIZE;
        default: ;
      endcase
      4'h6: case (roff)
        `KC705_TDD_BLOCK_ID:  rd_mux = `KC705_TDD_BLOCK_ID_RST;
        `KC705_TDD_CTRL:      rd_mux = {30'd0, tdd_ctrl};
        `KC705_TDD_FRAME_LEN: rd_mux = tdd_frame_len;
        `KC705_TDD_TX_ON:     rd_mux = tdd_tx_on;
        `KC705_TDD_TX_OFF:    rd_mux = tdd_tx_off;
        `KC705_TDD_ORX_ON:    rd_mux = tdd_orx_on;
        `KC705_TDD_ORX_OFF:   rd_mux = tdd_orx_off;
        `KC705_TDD_PA_ON:     rd_mux = tdd_pa_on;
        `KC705_TDD_PA_OFF:    rd_mux = tdd_pa_off;
        `KC705_TDD_LNA_ON:    rd_mux = tdd_lna_on;
        `KC705_TDD_LNA_OFF:   rd_mux = tdd_lna_off;
        `KC705_TDD_GPIO_OUT:  rd_mux = tdd_gpio_out;
        `KC705_TDD_GPIO_POL:  rd_mux = tdd_gpio_pol;
        default: ;
      endcase
      4'h7: case (roff)
        `KC705_SPEC_BLOCK_ID: rd_mux = `KC705_SPEC_BLOCK_ID_RST;
        `KC705_SPEC_CTRL:     rd_mux = spec_ctrl;
        `KC705_SPEC_FFT_LOG2: rd_mux = spec_log2;
        `KC705_SPEC_AVG:      rd_mux = spec_avg;
        `KC705_SPEC_WINDOW:   rd_mux = spec_window;
        `KC705_SPEC_FRAMES:   rd_mux = 32'd0;
        default: ;
      endcase
      4'h8: case (roff)
        `KC705_MBOX_DOORBELL:    rd_mux = mbox_doorbell;
        `KC705_MBOX_RESP_STATUS: rd_mux = mbox_resp_status;
        `KC705_MBOX_LOCK:        rd_mux = mbox_lock;
        `KC705_MBOX_BLOCK_ID:    rd_mux = `KC705_MBOX_BLOCK_ID_RST;
        default: ;
      endcase
      4'h9: case (roff)
        `KC705_PANEL_BLOCK_ID: rd_mux = `KC705_PANEL_BLOCK_ID_RST;
        `KC705_PANEL_CTRL:     rd_mux = {30'd0, panel_ctrl};
        `KC705_PANEL_ERRORS:   rd_mux = {25'd0, panel_errors};
        `KC705_PANEL_TX_RATE:  rd_mux = panel_tx_rate;
        `KC705_PANEL_ORX_RATE: rd_mux = panel_orx_rate;
        `KC705_PANEL_LEDS:     rd_mux = {24'd0, panel_leds};
        default: ;
      endcase
      default: ;
    endcase
  end

  always @(posedge clk) begin
    if (rst) begin
      s_axil_arready <= 0; s_axil_rvalid <= 0; s_axil_rresp <= 0; rstage <= 0;
      now_hi_l <= 0; ppsl_hi_l <= 0;
    end else begin
      s_axil_arready <= 0;
      case (rstage)
        2'd0: if (s_axil_arvalid && !s_axil_arready) begin
          ar_addr <= {s_axil_araddr[15:2], 2'b00};
          s_axil_arready <= 1;
          rstage <= 2'd1;
        end
        2'd1: begin                        // RAM read address and read mux registered
          // reading a _LO latches the matching _HI (same clock as the LO value is sampled)
          if (rblk == 4'h2 && roff == `KC705_TIME_NOW_LO)      now_hi_l  <= time_now[63:32];
          if (rblk == 4'h2 && roff == `KC705_TIME_PPS_LAST_LO) ppsl_hi_l <= pps_last[63:32];
          rstage <= 2'd2;
        end
        2'd2: begin
          s_axil_rdata  <= (rblk == 4'h8 && roff < 12'hFF0) ? rd_ram : rd_mux_q;
          s_axil_rvalid <= 1;
          rstage <= 2'd3;
        end
        2'd3: if (s_axil_rready) begin s_axil_rvalid <= 0; rstage <= 2'd0; end
      endcase
    end
  end
endmodule
`default_nettype wire
