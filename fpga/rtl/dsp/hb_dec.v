// Halfband decimator by 2 for one complex channel (16-bit I/Q, sample = {Q, I}).
//   SPC_IN = 2: two input samples per valid (earlier in [31:0]), one output per valid. Used as the first
//               stage at the JESD rate (2 samples per device clock).
//   SPC_IN = 1: one input sample per valid, one output every second valid.
// y[m] = 0.5 x[2m-c] + sum_k g_k (x[2m-c-(2k-1)] + x[2m-c+(2k-1)]), rounded, saturated to 16 bits.
// Latency: 5 clocks from the valid that completes the window to out_valid.
`timescale 1ns/1ps
`default_nettype none
module hb_dec #(
  parameter SPC_IN = 1
) (
  input  wire                   clk,
  input  wire                   rst,
  input  wire                   in_valid,
  input  wire [SPC_IN*32-1:0]   in_data,
  output reg                    out_valid,
  output reg  [31:0]            out_data
);
`include "hb_coef.vh"
  localparam C = (HB_N - 1) / 2;
  reg signed [15:0] xi [0:HB_N-1];
  reg signed [15:0] xq [0:HB_N-1];
  reg               ph;
  integer i;

  // window update
  wire take = in_valid && (SPC_IN == 2 || ph);
  always @(posedge clk) begin
    if (rst) ph <= 1'b0;
    else if (in_valid && SPC_IN == 1) ph <= ~ph;
    if (rst) begin
      for (i = 0; i < HB_N; i = i + 1) begin xi[i] <= 16'sd0; xq[i] <= 16'sd0; end
    end else if (in_valid) begin
      if (SPC_IN == 2) begin
        for (i = HB_N - 1; i >= 2; i = i - 1) begin xi[i] <= xi[i-2]; xq[i] <= xq[i-2]; end
        xi[1] <= in_data[15:0];  xq[1] <= in_data[31:16];
        xi[0] <= in_data[47:32]; xq[0] <= in_data[63:48];
      end else begin
        for (i = HB_N - 1; i >= 1; i = i - 1) begin xi[i] <= xi[i-1]; xq[i] <= xq[i-1]; end
        xi[0] <= in_data[15:0]; xq[0] <= in_data[31:16];
      end
    end
  end

  // pipeline: v0 window valid -> pre-add -> multiply -> partial sums -> sum -> round
  reg v0, v1, v2, v3, v4;
  reg signed [16:0] pi [1:HB_M];
  reg signed [16:0] pq [1:HB_M];
  reg signed [15:0] ci0, cq0, ci1, cq1, ci2, cq2;
  reg signed [35:0] mi [1:HB_M];
  reg signed [35:0] mq [1:HB_M];
  reg signed [39:0] si_a, si_b, sq_a, sq_b;
  reg signed [39:0] ti, tq;
  integer k;
  function automatic signed [15:0] sat16(input signed [39:0] v);
    // round (add half LSB of the 2^17 scale) then saturate
    reg signed [39:0] r;
    begin
      r = (v + 40'sd65536) >>> 17;
      if (r > 40'sd32767) sat16 = 16'sh7FFF;
      else if (r < -40'sd32768) sat16 = 16'sh8000;
      else sat16 = r[15:0];
    end
  endfunction
  always @(posedge clk) begin
    v0 <= take && !rst;
    // the window registers settle one clock after take
    v1 <= v0 && !rst;
    if (v0) begin
      for (k = 1; k <= HB_M; k = k + 1) begin
        pi[k] <= xi[C-(2*k-1)] + xi[C+(2*k-1)];
        pq[k] <= xq[C-(2*k-1)] + xq[C+(2*k-1)];
      end
      ci0 <= xi[C]; cq0 <= xq[C];
    end
    v2 <= v1 && !rst;
    if (v1) begin
      for (k = 1; k <= HB_M; k = k + 1) begin
        mi[k] <= pi[k] * hb_g(k);
        mq[k] <= pq[k] * hb_g(k);
      end
      ci1 <= ci0; cq1 <= cq0;
    end
    v3 <= v2 && !rst;
    if (v2) begin
      si_a <= mi[1] + mi[2] + mi[3] + mi[4] + mi[5] + $signed({{8{ci1[15]}}, ci1, 16'd0});
      si_b <= mi[6] + mi[7] + mi[8] + mi[9] + mi[10];
      sq_a <= mq[1] + mq[2] + mq[3] + mq[4] + mq[5] + $signed({{8{cq1[15]}}, cq1, 16'd0});
      sq_b <= mq[6] + mq[7] + mq[8] + mq[9] + mq[10];
    end
    v4 <= v3 && !rst;
    if (v3) begin
      ti <= si_a + si_b;
      tq <= sq_a + sq_b;
    end
    out_valid <= v4 && !rst;
    if (v4) out_data <= {sat16(tq), sat16(ti)};
  end
endmodule
`default_nettype wire
