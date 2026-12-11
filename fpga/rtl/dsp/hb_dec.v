// Halfband decimator by 2 for one complex channel (16-bit I/Q, sample = {Q, I}).
//   SPC_IN = 2: two input samples per valid (earlier in [31:0]), one output per valid. Used as the first
//               stage at the JESD rate (2 samples per device clock).
//   SPC_IN = 1: one input sample per valid, one output every second valid: on the valid with in_ph = 1
//               (the caller derives in_ph from the time count, so the decimation phase is fixed in time).
// y[m] = 0.5 x[2m-c] + sum_k g_k (x[2m-c-(2k-1)] + x[2m-c+(2k-1)]), rounded, saturated to 16 bits.
// Latency: 11 clocks from the valid that completes the window to out_valid (input register, window,
// hb_mac). The input register is replicated (max_fanout) so the window clock enables do not hang off
// the caller's valid logic.
// The window has no reset (power-up zero); rst only clears the phase and the valid chain.
`timescale 1ns/1ps
`default_nettype none
module hb_dec #(
  parameter SPC_IN = 1
) (
  input  wire                   clk,
  input  wire                   rst,
  input  wire                   in_valid,
  input  wire [SPC_IN*32-1:0]   in_data,
  input  wire                   in_ph,        // SPC_IN = 1: this valid completes an output
  output wire                   out_valid,
  output wire [31:0]            out_data
);
`include "hb_coef.vh"
  localparam C = (HB_N - 1) / 2;
  reg signed [15:0] xi [0:HB_N-1];
  reg signed [15:0] xq [0:HB_N-1];
  (* max_fanout = 64 *) reg v0 = 1'b0;
  (* max_fanout = 64 *) reg in_v_q = 1'b0;
  reg               in_ph_q = 1'b0;
  reg [SPC_IN*32-1:0] in_d_q = 0;
  integer i;
  initial for (i = 0; i < HB_N; i = i + 1) begin xi[i] = 0; xq[i] = 0; end

  always @(posedge clk) begin
    in_v_q  <= in_valid && !rst;
    in_d_q  <= in_data;
    in_ph_q <= in_ph;
  end
  wire take = in_v_q && (SPC_IN == 2 || in_ph_q);
  always @(posedge clk) begin
    v0 <= take && !rst;
    if (in_v_q) begin
      if (SPC_IN == 2) begin
        for (i = HB_N - 1; i >= 2; i = i - 1) begin xi[i] <= xi[i-2]; xq[i] <= xq[i-2]; end
        xi[1] <= in_d_q[15:0];  xq[1] <= in_d_q[31:16];
        xi[0] <= in_d_q[SPC_IN*32-17 -: 16]; xq[0] <= in_d_q[SPC_IN*32-1 -: 16];
      end else begin
        for (i = HB_N - 1; i >= 1; i = i - 1) begin xi[i] <= xi[i-1]; xq[i] <= xq[i-1]; end
        xi[0] <= in_d_q[15:0]; xq[0] <= in_d_q[31:16];
      end
    end
  end

  wire [HB_M*16-1:0] a_i, b_i, a_q, b_q;
  genvar k;
  generate
    for (k = 1; k <= HB_M; k = k + 1) begin : g_pair
      assign a_i[16*k-1 -: 16] = xi[C-(2*k-1)];
      assign b_i[16*k-1 -: 16] = xi[C+(2*k-1)];
      assign a_q[16*k-1 -: 16] = xq[C-(2*k-1)];
      assign b_q[16*k-1 -: 16] = xq[C+(2*k-1)];
    end
  endgenerate
  hb_mac #(.SHIFT(17), .CENTRE(1)) u_mac (
    .clk(clk), .rst(rst), .in_valid(v0), .a_i(a_i), .b_i(b_i), .a_q(a_q), .b_q(b_q),
    .c_i(xi[C]), .c_q(xq[C]), .out_valid(out_valid), .out_data(out_data));
endmodule
`default_nettype wire
