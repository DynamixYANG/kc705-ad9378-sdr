// KC705 + AD9378 bring-up: multi-channel clock frequency / edge counter with AXI4-Lite slave.
//
// Each measured input runs a free-running 32-bit edge counter in its own clock domain. The count
// crosses into the AXI clock domain with xpm_cdc_gray (the XPM macro carries its own bus-skew
// constraints). Every GATE_CYCLES AXI clocks the block latches the per-channel delta as FREQ[n],
// so FREQ[n] * REF_HZ / GATE_CYCLES is the input frequency in Hz (1 Hz resolution at the default
// 1 s gate). TOTAL[n] is the raw edge count and also works for sporadic pulses (SYSREF N-shot).
//
// Register map (byte offsets, all 32 bit, see ../docs/regmap_bringup.yaml):
//   0x00 BLOCK_ID    ro  0x42520001 ("BR", version 1)
//   0x04 DEVICE_ID   ro  0x4B373035 ("K705")
//   0x08 BUILD_TIME  ro  USR_ACCESS bitstream timestamp (raw, decoded by firmware)
//   0x0C SCRATCH     rw
//   0x10 NUM_CH      ro  number of measured inputs
//   0x14 GATE_CYCLES rw  gate length in AXI clocks (default REF_HZ = 1 s), minimum 1000
//   0x18 GATE_COUNT  ro  gates completed since reset (firmware waits for this to change)
//   0x1C REF_HZ      ro  AXI clock frequency the gate is counted in
//   0x20 UPTIME_LO   ro  AXI clocks since reset bits 31:0 (reading LO latches HI)
//   0x24 UPTIME_HI   ro
//   0x40 + 4*n FREQ[n]  ro  edges of input n counted during the last complete gate
//   0x80 + 4*n TOTAL[n] ro  edges of input n since configuration (wraps)
`timescale 1ns / 1ps
`default_nettype none

module bringup_freq_counter #(
  parameter integer NUM_CH = 8,
  parameter integer REF_HZ = 100000000
) (
  input  wire              s_axi_aclk,
  input  wire              s_axi_aresetn,
  input  wire [11:0]       s_axi_awaddr,
  input  wire              s_axi_awvalid,
  output reg               s_axi_awready,
  input  wire [31:0]       s_axi_wdata,
  input  wire [3:0]        s_axi_wstrb,
  input  wire              s_axi_wvalid,
  output reg               s_axi_wready,
  output wire [1:0]        s_axi_bresp,
  output reg               s_axi_bvalid,
  input  wire              s_axi_bready,
  input  wire [11:0]       s_axi_araddr,
  input  wire              s_axi_arvalid,
  output reg               s_axi_arready,
  output reg  [31:0]       s_axi_rdata,
  output wire [1:0]        s_axi_rresp,
  output reg               s_axi_rvalid,
  input  wire              s_axi_rready,

  input  wire [31:0]       build_time,
  input  wire [NUM_CH-1:0] meas_clk
);

  localparam [31:0] BLOCK_ID  = 32'h42520001;
  localparam [31:0] DEVICE_ID = 32'h4B373035;

  assign s_axi_bresp = 2'b00;
  assign s_axi_rresp = 2'b00;

  // ---------------------------------------------------------------- per-channel edge counters
  wire [32*NUM_CH-1:0] cnt_axi;

  genvar g;
  generate
    for (g = 0; g < NUM_CH; g = g + 1) begin : g_ch
      reg [31:0] cnt = 32'd0;
      // Feed cnt+1 so that the value XPM registers on an edge equals the value cnt takes on that
      // same edge; otherwise the last pulse of a burst (SYSREF N-shot) would never be seen.
      wire [31:0] cnt_next = cnt + 32'd1;
      always @(posedge meas_clk[g]) cnt <= cnt_next;

      xpm_cdc_gray #(
        .DEST_SYNC_FF          (3),
        .INIT_SYNC_FF          (0),
        .REG_OUTPUT            (1),
        .SIM_ASSERT_CHK        (0),
        .SIM_LOSSLESS_GRAY_CHK (0),
        .WIDTH                 (32)
      ) i_cdc (
        .src_clk      (meas_clk[g]),
        .src_in_bin   (cnt_next),
        .dest_clk     (s_axi_aclk),
        .dest_out_bin (cnt_axi[32*g +: 32])
      );
    end
  endgenerate

  // ---------------------------------------------------------------- gate, uptime
  reg [31:0] gate_cycles;
  reg [31:0] gate_cnt;
  reg [31:0] gate_count;
  reg [63:0] uptime;
  reg [31:0] uptime_hi_latch;
  reg [31:0] scratch;
  reg [32*NUM_CH-1:0] prev;
  reg [32*NUM_CH-1:0] freq;

  wire gate_tick = (gate_cnt == 32'd0);
  integer i;

  always @(posedge s_axi_aclk) begin
    if (!s_axi_aresetn) begin
      gate_cnt   <= REF_HZ - 1;
      gate_count <= 32'd0;
      uptime     <= 64'd0;
      prev       <= cnt_axi;
      freq       <= {32*NUM_CH{1'b0}};
    end else begin
      uptime <= uptime + 64'd1;
      if (gate_tick) begin
        gate_cnt   <= gate_cycles - 32'd1;
        gate_count <= gate_count + 32'd1;
        for (i = 0; i < NUM_CH; i = i + 1) begin
          freq[32*i +: 32] <= cnt_axi[32*i +: 32] - prev[32*i +: 32];
          prev[32*i +: 32] <= cnt_axi[32*i +: 32];
        end
      end else begin
        gate_cnt <= gate_cnt - 32'd1;
      end
    end
  end

  // ---------------------------------------------------------------- AXI4-Lite write
  reg [11:0] wr_addr;
  reg        aw_done, w_done;
  reg [31:0] wr_data;

  always @(posedge s_axi_aclk) begin
    if (!s_axi_aresetn) begin
      s_axi_awready <= 1'b0;
      s_axi_wready  <= 1'b0;
      s_axi_bvalid  <= 1'b0;
      aw_done       <= 1'b0;
      w_done        <= 1'b0;
      gate_cycles   <= REF_HZ;
      scratch       <= 32'd0;
    end else begin
      s_axi_awready <= 1'b0;
      s_axi_wready  <= 1'b0;
      if (s_axi_awvalid && !aw_done && !s_axi_awready && !s_axi_bvalid) begin
        s_axi_awready <= 1'b1;
        wr_addr       <= s_axi_awaddr;
        aw_done       <= 1'b1;
      end
      if (s_axi_wvalid && !w_done && !s_axi_wready && !s_axi_bvalid) begin
        s_axi_wready <= 1'b1;
        wr_data      <= s_axi_wdata;
        w_done       <= 1'b1;
      end
      if (aw_done && w_done && !s_axi_bvalid) begin
        case (wr_addr[7:2])
          6'h03: scratch <= wr_data;
          6'h05: gate_cycles <= (wr_data < 32'd1000) ? 32'd1000 : wr_data;
          default: ;
        endcase
        s_axi_bvalid <= 1'b1;
        aw_done      <= 1'b0;
        w_done       <= 1'b0;
      end
      if (s_axi_bvalid && s_axi_bready)
        s_axi_bvalid <= 1'b0;
    end
  end

  // ---------------------------------------------------------------- AXI4-Lite read
  function [31:0] rd_mux(input [11:0] a);
    integer n;
    begin
      rd_mux = 32'd0;
      if (a[11:8] == 4'h0) begin
        case (a[7:2])
          6'h00: rd_mux = BLOCK_ID;
          6'h01: rd_mux = DEVICE_ID;
          6'h02: rd_mux = build_time;
          6'h03: rd_mux = scratch;
          6'h04: rd_mux = NUM_CH;
          6'h05: rd_mux = gate_cycles;
          6'h06: rd_mux = gate_count;
          6'h07: rd_mux = REF_HZ;
          6'h08: rd_mux = uptime[31:0];
          6'h09: rd_mux = uptime_hi_latch;
          default: begin
            n = a[5:2];
            if (a[7:6] == 2'b01 && n < NUM_CH) rd_mux = freq[32*n +: 32];
            if (a[7:6] == 2'b10 && n < NUM_CH) rd_mux = cnt_axi[32*n +: 32];
          end
        endcase
      end
    end
  endfunction

  always @(posedge s_axi_aclk) begin
    if (!s_axi_aresetn) begin
      s_axi_arready   <= 1'b0;
      s_axi_rvalid    <= 1'b0;
      s_axi_rdata     <= 32'd0;
      uptime_hi_latch <= 32'd0;
    end else begin
      s_axi_arready <= 1'b0;
      if (s_axi_arvalid && !s_axi_arready && !s_axi_rvalid) begin
        s_axi_arready <= 1'b1;
        s_axi_rdata   <= rd_mux(s_axi_araddr);
        s_axi_rvalid  <= 1'b1;
        if (s_axi_araddr[11:2] == 10'h008)
          uptime_hi_latch <= uptime[63:32];
      end
      if (s_axi_rvalid && s_axi_rready)
        s_axi_rvalid <= 1'b0;
    end
  end

endmodule

`default_nettype wire
