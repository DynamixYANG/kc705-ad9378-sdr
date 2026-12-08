// 64-bit sample counter in the JESD device-clock domain.
// SPC samples per channel per clock (2 for L=4 M=4 F=2 at device clock = sample rate / 2),
// so the counter advances by SPC every cycle and timestamps are multiples of SPC.
`timescale 1ns/1ps
`default_nettype none
module timekeeper #(
  parameter SPC = 2
) (
  input  wire        clk,
  input  wire        rst,
  // control (from TIME block)
  input  wire [63:0] set_val,
  input  wire        set_now,        // pulse
  input  wire        set_next_pps,   // pulse: arm, load on next PPS edge
  input  wire [1:0]  pps_src,        // 0 internal (from sample_rate), 1 external
  input  wire [31:0] sample_rate,    // Hz, written by firmware (SYS.SAMPLE_RATE)
  input  wire        pps_ext,        // asynchronous, from SMA
  // outputs
  output reg  [63:0] time_now,
  output reg         pps,            // one-cycle pulse on the selected PPS edge
  output reg  [31:0] pps_count,
  output reg  [63:0] pps_last,
  output reg         set_armed
);
  // external PPS: 3-flop sync + rising edge
  (* ASYNC_REG = "TRUE" *) reg [2:0] pps_sync;
  reg pps_ext_d;
  always @(posedge clk) begin
    pps_sync  <= {pps_sync[1:0], pps_ext};
    pps_ext_d <= pps_sync[2];
  end
  wire pps_ext_edge = pps_sync[2] & ~pps_ext_d;

  // internal PPS: once per sample_rate samples
  reg [31:0] int_cnt;
  wire [31:0] int_period = (sample_rate / SPC);
  reg  int_edge;
  always @(posedge clk) begin
    int_edge <= 1'b0;
    if (rst || int_period == 0) begin
      int_cnt <= 32'd0;
    end else if (int_cnt >= int_period - 1) begin
      int_cnt  <= 32'd0;
      int_edge <= 1'b1;
    end else begin
      int_cnt <= int_cnt + 32'd1;
    end
  end

  wire pps_edge = (pps_src == 2'd1) ? pps_ext_edge : int_edge;

  always @(posedge clk) begin
    pps <= 1'b0;
    if (rst) begin
      time_now  <= 64'd0;
      pps_count <= 32'd0;
      pps_last  <= 64'd0;
      set_armed <= 1'b0;
    end else begin
      if (set_next_pps)
        set_armed <= 1'b1;
      if (pps_edge) begin
        pps       <= 1'b1;
        pps_count <= pps_count + 32'd1;
      end
      if (set_now) begin
        time_now  <= set_val;
        set_armed <= 1'b0;
      end else if (pps_edge && set_armed) begin
        time_now  <= set_val;
        pps_last  <= set_val;
        set_armed <= 1'b0;
      end else begin
        time_now <= time_now + SPC;
        if (pps_edge)
          pps_last <= time_now + SPC;
      end
    end
  end
endmodule
`default_nettype wire
