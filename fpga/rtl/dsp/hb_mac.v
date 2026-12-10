// Pipelined symmetric-FIR MAC shared by hb_dec / hb_int: one complex output per valid.
//   p[k] = (a[k] + b[k]) * g_k  (pre-add, DSP48 A/D/M/P registers), then a registered binary adder
//   tree, then round (>>> SHIFT with half-LSB) and saturate in two more stages. No data resets:
//   only the valid chain resets, so the wide data registers carry no reset or CE fan-out from rst.
// Latency: 9 clocks from in_valid to out_valid (pre-add, M, P, 4 adder levels, round, saturate).
`timescale 1ns/1ps
`default_nettype none
(* use_dsp = "yes" *)
module hb_mac #(
  parameter SHIFT = 17,          // 17: decimator (scale 2^17); 16: interpolator (gain 2)
  parameter CENTRE = 1           // 1: add c << 16 (decimator centre tap 0.5)
) (
  input  wire              clk,
  input  wire              rst,
  input  wire              in_valid,
  input  wire [10*16-1:0]  a_i, b_i, a_q, b_q,   // HB_M = 10 pairs, k = 1..HB_M at [16k-1 -: 16]
  input  wire [15:0]       c_i, c_q,
  output reg               out_valid,
  output reg  [31:0]       out_data
);
`include "hb_coef.vh"
  localparam LAT = 8;
  reg [LAT-1:0] v = {LAT{1'b0}};
  always @(posedge clk) v <= rst ? {LAT{1'b0}} : {v[LAT-2:0], in_valid};
  always @(posedge clk) out_valid <= !rst && v[LAT-1];

  genvar k;
  // stage 1: pre-add, stage 2: multiply (M), stage 3: product register (P)
  wire signed [35:0] pi [1:10];
  wire signed [35:0] pq [1:10];
  generate
    for (k = 1; k <= 10; k = k + 1) begin : g_tap
      reg signed [16:0] ad_i = 0, ad_q = 0;
      reg signed [35:0] m_i = 0, m_q = 0, p_i = 0, p_q = 0;
      always @(posedge clk) begin
        ad_i <= $signed(a_i[16*k-1 -: 16]) + $signed(b_i[16*k-1 -: 16]);
        ad_q <= $signed(a_q[16*k-1 -: 16]) + $signed(b_q[16*k-1 -: 16]);
        m_i  <= ad_i * hb_g(k);
        m_q  <= ad_q * hb_g(k);
        p_i  <= m_i;
        p_q  <= m_q;
      end
      assign pi[k] = p_i;
      assign pq[k] = p_q;
    end
  endgenerate
  // centre tap delayed to line up with the products (3 stages)
  reg signed [15:0] ci1 = 0, cq1 = 0, ci2 = 0, cq2 = 0, ci3 = 0, cq3 = 0;
  always @(posedge clk) begin
    ci1 <= c_i; cq1 <= c_q; ci2 <= ci1; cq2 <= cq1; ci3 <= ci2; cq3 <= cq2;
  end
  wire signed [39:0] cen_i = CENTRE ? $signed({{8{ci3[15]}}, ci3, 16'd0}) : 40'sd0;
  wire signed [39:0] cen_q = CENTRE ? $signed({{8{cq3[15]}}, cq3, 16'd0}) : 40'sd0;

  // adder tree: 11 terms -> 6 -> 3 -> 2 -> 1 (stages 4..7)
  reg signed [39:0] l1i [0:5];
  reg signed [39:0] l1q [0:5];
  reg signed [39:0] l2i [0:2];
  reg signed [39:0] l2q [0:2];
  reg signed [39:0] l3i0, l3i1, l3q0, l3q1, l4i, l4q;
  integer j;
  always @(posedge clk) begin
    for (j = 0; j < 5; j = j + 1) begin
      l1i[j] <= pi[2*j+1] + pi[2*j+2];
      l1q[j] <= pq[2*j+1] + pq[2*j+2];
    end
    l1i[5] <= cen_i; l1q[5] <= cen_q;
    for (j = 0; j < 3; j = j + 1) begin
      l2i[j] <= l1i[2*j] + l1i[2*j+1];
      l2q[j] <= l1q[2*j] + l1q[2*j+1];
    end
    l3i0 <= l2i[0] + l2i[1]; l3i1 <= l2i[2];
    l3q0 <= l2q[0] + l2q[1]; l3q1 <= l2q[2];
    l4i <= l3i0 + l3i1;
    l4q <= l3q0 + l3q1;
  end
  // stage 8: round, stage 9: saturate
  reg signed [39:0] ri = 0, rq = 0;
  function automatic [15:0] sat(input signed [39:0] r);
    sat = (r > 40'sd32767) ? 16'h7FFF : (r < -40'sd32768) ? 16'h8000 : r[15:0];
  endfunction
  always @(posedge clk) begin
    ri <= (l4i + (40'sd1 <<< (SHIFT - 1))) >>> SHIFT;
    rq <= (l4q + (40'sd1 <<< (SHIFT - 1))) >>> SHIFT;
    out_data <= {sat(rq), sat(ri)};
  end
  initial begin
    for (j = 0; j < 6; j = j + 1) begin l1i[j] = 0; l1q[j] = 0; end
    for (j = 0; j < 3; j = j + 1) begin l2i[j] = 0; l2q[j] = 0; end
    l3i0 = 0; l3i1 = 0; l3q0 = 0; l3q1 = 0; l4i = 0; l4q = 0; out_data = 0; out_valid = 0;
  end
endmodule
`default_nettype wire
