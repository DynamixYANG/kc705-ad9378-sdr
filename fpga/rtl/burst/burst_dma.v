// DDR3 burst DMA, MIG AXI clock domain (ui_clk, 200 MHz, 512-bit AXI4).
// Read engine : streams [rd_base, rd_base+rd_len) rd_repeat times (0 = until rd_stop) into m_axis.
//               Bursts are issued only when the downstream FIFO has room for them, counting beats
//               already requested, so the read data channel never back-pressures the MIG.
// Write engine: writes everything arriving on s_axis to consecutive addresses from wr_base;
//               full 4 KB bursts as data arrives, and the remainder after wr_flush.
// No burst crosses a 4 KB boundary. Lengths and bases are multiples of 64 bytes.
`timescale 1ns/1ps
`default_nettype none
module burst_dma #(
  parameter AW = 30,
  parameter DW = 512,
  parameter IDW = 4,
  parameter MAX_BEATS = 64             // 4 KB at 512 bit
) (
  input  wire            clk,
  input  wire            rst,
  // read control (pulses + quasi-static values)
  input  wire            rd_start,
  input  wire            rd_stop,
  input  wire [31:0]     rd_base,
  input  wire [31:0]     rd_len,
  input  wire [31:0]     rd_repeat,
  output reg             rd_busy,
  output wire            rd_active,          // busy, or data still in flight / being discarded
  input  wire [15:0]     rd_room,            // free DW beats in the downstream FIFO
  // write control
  input  wire            wr_start,
  input  wire            wr_flush,
  input  wire [31:0]     wr_base,
  output reg  [31:0]     wr_bytes,           // bytes written and acknowledged since wr_start
  output wire            wr_idle,
  // streams
  output wire [DW-1:0]   m_axis_tdata,
  output wire            m_axis_tvalid,
  input  wire [DW-1:0]   s_axis_tdata,
  input  wire            s_axis_tvalid,
  output wire            s_axis_tready,
  input  wire [15:0]     s_axis_avail,       // beats available in the upstream FIFO
  // AXI4 master
  output wire [IDW-1:0]  m_axi_awid,
  output reg  [AW-1:0]   m_axi_awaddr,
  output reg  [7:0]      m_axi_awlen,
  output wire [2:0]      m_axi_awsize,
  output wire [1:0]      m_axi_awburst,
  output wire            m_axi_awlock,
  output wire [3:0]      m_axi_awcache,
  output wire [2:0]      m_axi_awprot,
  output reg             m_axi_awvalid,
  input  wire            m_axi_awready,
  output wire [DW-1:0]   m_axi_wdata,
  output wire [DW/8-1:0] m_axi_wstrb,
  output wire            m_axi_wlast,
  output wire            m_axi_wvalid,
  input  wire            m_axi_wready,
  input  wire [IDW-1:0]  m_axi_bid,
  input  wire [1:0]      m_axi_bresp,
  input  wire            m_axi_bvalid,
  output wire            m_axi_bready,
  output wire [IDW-1:0]  m_axi_arid,
  output reg  [AW-1:0]   m_axi_araddr,
  output reg  [7:0]      m_axi_arlen,
  output wire [2:0]      m_axi_arsize,
  output wire [1:0]      m_axi_arburst,
  output wire            m_axi_arlock,
  output wire [3:0]      m_axi_arcache,
  output wire [2:0]      m_axi_arprot,
  output reg             m_axi_arvalid,
  input  wire            m_axi_arready,
  input  wire [IDW-1:0]  m_axi_rid,
  input  wire [DW-1:0]   m_axi_rdata,
  input  wire [1:0]      m_axi_rresp,
  input  wire            m_axi_rlast,
  input  wire            m_axi_rvalid,
  output wire            m_axi_rready
);
  localparam BB = DW / 8;                 // bytes per beat
  localparam SZ = $clog2(BB);
  assign m_axi_awid = 0;  assign m_axi_arid = 0;
  assign m_axi_awsize = SZ[2:0]; assign m_axi_arsize = SZ[2:0];
  assign m_axi_awburst = 2'b01; assign m_axi_arburst = 2'b01;
  assign m_axi_awlock = 1'b0; assign m_axi_arlock = 1'b0;
  assign m_axi_awcache = 4'b0011; assign m_axi_arcache = 4'b0011;
  assign m_axi_awprot = 3'b000; assign m_axi_arprot = 3'b000;

  // beats until the next 4 KB boundary, capped at MAX_BEATS and at `left`
  function [8:0] burst_beats(input [31:0] addr, input [31:0] left_beats);
    reg [31:0] to_4k;
    begin
      to_4k = (32'h1000 - {20'd0, addr[11:0]}) >> SZ;
      burst_beats = (left_beats < to_4k) ? left_beats[8:0] : to_4k[8:0];
      if (burst_beats > MAX_BEATS) burst_beats = MAX_BEATS;
    end
  endfunction

  // ================================================================ read engine
  reg  [31:0] r_addr, r_left_beats, r_reps_left;
  reg         r_infinite;
  // next burst size, registered (timing): r_ok is low for the clock after r_addr / r_left_beats change
  reg  [8:0]  r_beats = 9'd0;
  reg         r_last = 1'b0, r_ok = 1'b0;
  always @(posedge clk) begin
    r_beats <= burst_beats(r_addr, r_left_beats);
    r_last  <= (r_left_beats == {23'd0, burst_beats(r_addr, r_left_beats)});
  end
  reg  [15:0] r_outstanding;             // beats requested but not yet returned
  wire        r_issue = rd_busy && r_ok && !m_axi_arvalid && (r_left_beats != 0) && (rd_room >= r_outstanding + r_beats);
  always @(posedge clk) r_ok <= !(rst || rd_start || rd_stop || r_issue);
  wire        r_ret   = m_axi_rvalid && m_axi_rready;

  assign m_axi_rready  = 1'b1;          // room was reserved by the credit counter
  reg r_drop;                            // after rd_stop, discard data still in flight
  // R data registered once before the FIFO (timing: the MIG / interconnect R channel is not re-timed)
  reg [DW-1:0] r_q;
  reg          r_qv = 1'b0;
  always @(posedge clk) begin
    r_q  <= m_axi_rdata;
    r_qv <= m_axi_rvalid && !r_drop && !rst;
  end
  assign m_axis_tdata  = r_q;
  assign m_axis_tvalid = r_qv;
  assign rd_active = rd_busy || r_drop || (r_outstanding != 0) || m_axi_arvalid || r_qv;

  always @(posedge clk) begin
    if (rst) begin
      rd_busy <= 0; m_axi_arvalid <= 0; r_outstanding <= 0; r_drop <= 0;
      r_left_beats <= 0;
    end else begin
      r_outstanding <= r_outstanding + (r_issue ? {7'd0, r_beats} : 16'd0) - (r_ret ? 16'd1 : 16'd0);
      if (r_drop && r_outstanding == 0 && !m_axi_arvalid) r_drop <= 0;

      if (m_axi_arvalid && m_axi_arready) m_axi_arvalid <= 0;

      if (rd_start) begin
        rd_busy      <= 1;
        r_drop       <= 0;
        r_addr       <= rd_base;
        r_left_beats <= rd_len >> SZ;
        r_reps_left  <= rd_repeat;
        r_infinite   <= (rd_repeat == 0);
      end else if (rd_stop) begin
        rd_busy <= 0;
        r_left_beats <= 0;
        r_drop  <= 1;
      end else if (r_issue) begin
        m_axi_araddr  <= r_addr[AW-1:0];
        m_axi_arlen   <= r_beats - 1;
        m_axi_arvalid <= 1;
        if (r_last) begin
          // end of one pass over the region
          if (r_infinite || r_reps_left > 1) begin
            r_addr       <= rd_base;
            r_left_beats <= rd_len >> SZ;
            r_reps_left  <= r_reps_left - 1;
          end else begin
            r_left_beats <= 0;
          end
        end else begin
          r_addr       <= r_addr + ({23'd0, r_beats} << SZ);
          r_left_beats <= r_left_beats - r_beats;
        end
      end else if (rd_busy && r_left_beats == 0 && r_outstanding == 0 && !m_axi_arvalid) begin
        rd_busy <= 0;
      end
    end
  end

  // ================================================================ write engine
  reg  [31:0] w_addr;
  reg         w_flushing;
  reg  [8:0]  w_beats_left;       // beats left in the current data burst
  reg         w_active;           // AW issued, data phase running
  reg  [15:0] w_bursts_out;       // bursts waiting for B
  reg  [8:0]  len_q [0:15];
  reg  [3:0]  len_wp, len_rp;
  // FIFO depth excludes words already in its output registers: at the tail (flushing) send what is valid
  wire [15:0] w_avail = (s_axis_avail == 0 && s_axis_tvalid && w_flushing) ? 16'd1 : s_axis_avail;
  // burst size from registers (timing). The FIFO level only grows while no burst is active, so a
  // one-clock-old w_can is never too large; w_ok skips the clock after w_addr changes or a FIFO read.
  reg  [8:0]  w_can = 9'd0;
  reg         w_full_burst = 1'b0, w_nz = 1'b0, w_ok = 1'b0;
  always @(posedge clk) begin
    w_can        <= burst_beats(w_addr, {16'd0, w_avail});
    w_full_burst <= (burst_beats(w_addr, {16'd0, w_avail}) == MAX_BEATS) ||
                    (burst_beats(w_addr, {16'd0, w_avail}) == burst_beats(w_addr, 32'hFFFF));
    w_nz         <= (w_avail != 0);
  end
  wire        w_issue = w_ok && !w_active && !m_axi_awvalid && w_nz &&
                        (w_full_burst || w_flushing) && (w_bursts_out < 8);

  // W channel through a 2-entry skid buffer: wvalid / wdata / wlast come from registers and wready
  // never reaches the FIFO. Beats are counted as they enter the buffer.
  reg          wo_v = 1'b0, wsp_v = 1'b0;
  reg [DW-1:0] wo_d, wsp_d;
  reg          wo_l, wsp_l;
  wire         w_in_ready = !wsp_v;
  wire         w_in_fire  = w_active && s_axis_tvalid && w_in_ready;
  wire         w_in_last  = (w_beats_left == 1);
  always @(posedge clk) begin
    if (rst) begin
      wo_v <= 1'b0; wsp_v <= 1'b0;
    end else if (!wo_v || m_axi_wready) begin
      if (wsp_v) begin
        wo_v <= 1'b1; wo_d <= wsp_d; wo_l <= wsp_l; wsp_v <= 1'b0;
      end else if (w_in_fire) begin
        wo_v <= 1'b1; wo_d <= s_axis_tdata; wo_l <= w_in_last;
      end else begin
        wo_v <= 1'b0;
      end
    end else if (w_in_fire) begin
      wsp_v <= 1'b1; wsp_d <= s_axis_tdata; wsp_l <= w_in_last;
    end
  end
  assign m_axi_wdata  = wo_d;
  assign m_axi_wstrb  = {BB{1'b1}};
  assign m_axi_wvalid = wo_v;
  assign m_axi_wlast  = wo_l;
  assign s_axis_tready = w_active && w_in_ready;
  assign m_axi_bready = 1'b1;
  assign wr_idle = !w_active && !m_axi_awvalid && (w_bursts_out == 0) && (w_avail == 0) && !wo_v && !wsp_v;

  always @(posedge clk) w_ok <= !(rst || wr_start || w_issue || w_in_fire);   // no stale level after a read
  always @(posedge clk) begin
    if (rst) begin
      m_axi_awvalid <= 0; w_active <= 0; w_bursts_out <= 0; wr_bytes <= 0; w_flushing <= 0;
      len_wp <= 0; len_rp <= 0; w_addr <= 0;
    end else begin
      if (wr_start) begin
        w_addr     <= wr_base;
        wr_bytes   <= 0;
        w_flushing <= 0;
      end
      if (wr_flush) w_flushing <= 1;
      if (m_axi_awvalid && m_axi_awready) m_axi_awvalid <= 0;
      if (w_issue && !wr_start) begin
        m_axi_awaddr  <= w_addr[AW-1:0];
        m_axi_awlen   <= w_can - 1;
        m_axi_awvalid <= 1;
        w_active      <= 1;
        w_beats_left  <= w_can;
        w_addr        <= w_addr + ({23'd0, w_can} << SZ);
        len_q[len_wp] <= w_can;
        len_wp        <= len_wp + 1;
      end
      if (w_in_fire) begin
        w_beats_left <= w_beats_left - 1;
        if (w_beats_left == 1) w_active <= 0;
      end
      w_bursts_out <= w_bursts_out + ((w_issue && !wr_start) ? 16'd1 : 16'd0) - (m_axi_bvalid ? 16'd1 : 16'd0);
      if (m_axi_bvalid) begin
        wr_bytes <= wr_bytes + ({23'd0, len_q[len_rp]} << SZ);
        len_rp   <= len_rp + 1;
      end
    end
  end
endmodule
`default_nettype wire
