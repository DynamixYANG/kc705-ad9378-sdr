// Halfband interpolator by 2 for one complex channel (16-bit I/Q, sample = {Q, I}).
// Each input sample u[m] gives two outputs:
//   z[2m]   = 2 sum_k g_k (u[m-M+k] + u[m-M-k+1])     (FIR phase)
//   z[2m+1] = u[m-M+1]                                  (centre tap 0.5 x gain 2)
//   SPC_OUT = 2: both outputs together, out_data = {z[2m+1], z[2m]}, one out_valid per input.
//   SPC_OUT = 1: out_stb pulls the outputs one at a time (z[2m] then z[2m+1]); the caller strobes twice per
//                input period with a fixed phase, so each pair is read exactly once.
// Latency: 5 clocks from in_valid to the pair being ready.
`timescale 1ns/1ps
`default_nettype none
module hb_int #(
  parameter SPC_OUT = 2
) (
  input  wire                  clk,
  input  wire                  rst,
  input  wire                  in_valid,
  input  wire [31:0]           in_data,
  input  wire                  out_stb,       // SPC_OUT = 1 only
  output reg                   out_valid,
  output reg  [SPC_OUT*32-1:0] out_data
);
`include "hb_coef.vh"
  localparam W = 2 * HB_M;
  reg signed [15:0] ui [0:W-1];
  reg signed [15:0] uq [0:W-1];
  integer i, k;
  always @(posedge clk)
    if (rst) begin
      for (i = 0; i < W; i = i + 1) begin ui[i] <= 16'sd0; uq[i] <= 16'sd0; end
    end else if (in_valid) begin
      for (i = W - 1; i >= 1; i = i - 1) begin ui[i] <= ui[i-1]; uq[i] <= uq[i-1]; end
      ui[0] <= in_data[15:0]; uq[0] <= in_data[31:16];
    end

  reg v0, v1, v2, v3, v4;
  reg signed [16:0] pi [1:HB_M];
  reg signed [16:0] pq [1:HB_M];
  reg signed [35:0] mi [1:HB_M];
  reg signed [35:0] mq [1:HB_M];
  reg signed [39:0] si_a, si_b, sq_a, sq_b, ti, tq;
  reg signed [15:0] oi0, oq0, oi1, oq1, oi2, oq2, oi3, oq3;
  function automatic signed [15:0] sat16(input signed [39:0] v);   // v scaled 2^16 (gain 2)
    reg signed [39:0] r;
    begin
      r = (v + 40'sd32768) >>> 16;
      if (r > 40'sd32767) sat16 = 16'sh7FFF;
      else if (r < -40'sd32768) sat16 = 16'sh8000;
      else sat16 = r[15:0];
    end
  endfunction
  reg [31:0] pair_lo, pair_hi;
  reg        pair_new;
  always @(posedge clk) begin
    v0 <= in_valid && !rst;
    v1 <= v0 && !rst;
    if (v0) begin
      for (k = 1; k <= HB_M; k = k + 1) begin
        pi[k] <= ui[HB_M-k] + ui[HB_M+k-1];
        pq[k] <= uq[HB_M-k] + uq[HB_M+k-1];
      end
      oi0 <= ui[HB_M-1]; oq0 <= uq[HB_M-1];
    end
    v2 <= v1 && !rst;
    if (v1) begin
      for (k = 1; k <= HB_M; k = k + 1) begin
        mi[k] <= pi[k] * hb_g(k);
        mq[k] <= pq[k] * hb_g(k);
      end
      oi1 <= oi0; oq1 <= oq0;
    end
    v3 <= v2 && !rst;
    if (v2) begin
      si_a <= mi[1] + mi[2] + mi[3] + mi[4] + mi[5];
      si_b <= mi[6] + mi[7] + mi[8] + mi[9] + mi[10];
      sq_a <= mq[1] + mq[2] + mq[3] + mq[4] + mq[5];
      sq_b <= mq[6] + mq[7] + mq[8] + mq[9] + mq[10];
      oi2 <= oi1; oq2 <= oq1;
    end
    v4 <= v3 && !rst;
    if (v3) begin
      ti <= si_a + si_b;
      tq <= sq_a + sq_b;
      oi3 <= oi2; oq3 <= oq2;
    end
    pair_new <= 1'b0;
    if (rst) begin
      pair_lo <= 32'd0; pair_hi <= 32'd0;
    end else if (v4) begin
      pair_lo <= {sat16(tq), sat16(ti)};
      pair_hi <= {oq3, oi3};
      pair_new <= 1'b1;
    end
  end

  generate
    if (SPC_OUT == 2) begin : g_spc2
      always @(posedge clk) begin
        out_valid <= pair_new && !rst;
        if (pair_new) out_data <= {pair_hi, pair_lo};
      end
    end else begin : g_spc1
      reg        second;
      reg [31:0] hold;
      always @(posedge clk) begin
        out_valid <= 1'b0;
        if (rst) begin second <= 1'b0; out_data <= 32'd0; end
        else if (out_stb) begin
          out_valid <= 1'b1;
          if (!second) begin out_data <= pair_lo; hold <= pair_hi; second <= 1'b1; end
          else begin out_data <= hold; second <= 1'b0; end
        end
      end
    end
  endgenerate
endmodule
`default_nettype wire
