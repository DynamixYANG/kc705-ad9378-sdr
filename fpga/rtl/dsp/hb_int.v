// Halfband interpolator by 2 for one complex channel (16-bit I/Q, sample = {Q, I}).
// Each input sample u[m] gives two outputs:
//   z[2m]   = 2 sum_k g_k (u[m-M+k] + u[m-M-k+1])     (FIR phase)
//   z[2m+1] = u[m-M+1]                                  (centre tap 0.5 x gain 2)
//   SPC_OUT = 2: both outputs together, out_data = {z[2m+1], z[2m]}, one out_valid per input.
//   SPC_OUT = 1: out_stb pulls the outputs one at a time (z[2m] then z[2m+1]); the caller strobes twice per
//                input period with a fixed phase and says which half each strobe reads (out_ph, from the
//                time count), so each pair is read exactly once and the output timing does not depend on
//                when the rate was selected.
// Latency: 12 clocks from in_valid to the pair being ready (input register + window + hb_mac + pair
// register). The input register is replicated (max_fanout) for the window clock enables.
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
  input  wire                  out_ph,        // SPC_OUT = 1: 0 = this strobe reads z[2m], 1 = z[2m+1]
  output reg                   out_valid,
  output reg  [SPC_OUT*32-1:0] out_data
);
`include "hb_coef.vh"
  localparam W = 2 * HB_M;
  localparam ML = 9;                 // hb_mac latency
  reg signed [15:0] ui [0:W-1];
  reg signed [15:0] uq [0:W-1];
  (* max_fanout = 64 *) reg v0 = 1'b0;
  (* max_fanout = 64 *) reg in_v_q = 1'b0;
  reg [31:0]        in_d_q = 32'd0;
  integer i;
  initial for (i = 0; i < W; i = i + 1) begin ui[i] = 0; uq[i] = 0; end
  always @(posedge clk) begin
    in_v_q <= in_valid && !rst;
    in_d_q <= in_data;
    v0 <= in_v_q && !rst;
    if (in_v_q) begin
      for (i = W - 1; i >= 1; i = i - 1) begin ui[i] <= ui[i-1]; uq[i] <= uq[i-1]; end
      ui[0] <= in_d_q[15:0]; uq[0] <= in_d_q[31:16];
    end
  end

  wire [HB_M*16-1:0] a_i, b_i, a_q, b_q;
  genvar k;
  generate
    for (k = 1; k <= HB_M; k = k + 1) begin : g_pair
      assign a_i[16*k-1 -: 16] = ui[HB_M-k];
      assign b_i[16*k-1 -: 16] = ui[HB_M+k-1];
      assign a_q[16*k-1 -: 16] = uq[HB_M-k];
      assign b_q[16*k-1 -: 16] = uq[HB_M+k-1];
    end
  endgenerate
  wire        f_valid;
  wire [31:0] f_data;
  hb_mac #(.SHIFT(16), .CENTRE(0)) u_mac (
    .clk(clk), .rst(rst), .in_valid(v0), .a_i(a_i), .b_i(b_i), .a_q(a_q), .b_q(b_q),
    .c_i(16'd0), .c_q(16'd0), .out_valid(f_valid), .out_data(f_data));
  // centre phase z[2m+1] = u[m-M+1], delayed to line up with the FIR phase
  reg [31:0] cd [0:ML-1];
  initial for (i = 0; i < ML; i = i + 1) cd[i] = 0;
  always @(posedge clk) begin
    cd[0] <= {uq[HB_M-1], ui[HB_M-1]};
    for (i = 1; i < ML; i = i + 1) cd[i] <= cd[i-1];
  end

  reg [31:0] pair_lo = 32'd0, pair_hi = 32'd0;
  initial out_data = 0;
  reg        pair_new;
  always @(posedge clk) begin
    pair_new <= 1'b0;
    if (f_valid) begin   // no data reset (timing); f_valid is already gated by rst
      pair_lo <= f_data;
      pair_hi <= cd[ML-1];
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
      reg [31:0] hold = 32'd0;
      always @(posedge clk) begin
        out_valid <= 1'b0;
        if (out_stb && !rst) begin
          out_valid <= 1'b1;
          if (!out_ph) begin out_data <= pair_lo; hold <= pair_hi; end
          else out_data <= hold;
        end
      end
    end
  endgenerate
endmodule
`default_nettype wire
