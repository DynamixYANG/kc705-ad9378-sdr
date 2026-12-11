// Tx interpolation by 2^log2d (2, 4, 8) with cascaded halfbands, both Tx slots.
// Pulls 128-bit stream words (2 channels: {ch1 t+1, ch0 t+1, ch1 t, ch0 t}; 1 channel: 4 samples of the
// slot in chan_mask) at the host sample rate and drives the JESD bus (SPC = 2) every clock.
// The pull cadence is locked to time_now: host sample k covers device ticks [kD, (k+1)D), and a word is
// taken when time_now is a multiple of 2D (2 channels) or 4D (1 channel). The output never stalls; an
// empty source gives zeros, as in the bypass path. log2d = 0 is not handled here (the core uses iq_unpack).
// A sample taken at time_now = t reaches the bus at t + DELAY_n ticks (DELAY_1/2/3 = 47/113/221 in
// test_resample.py; 51/117/225 at the DAC in the core, test_dp_core.py test_burst_align).
// ready is the take strobe for `word` (combinational, like iq_unpack). bus is registered.
`timescale 1ns/1ps
`default_nettype none
module tx_interp #(
  // pull-grid phase per rate, in ticks: words are pulled when time_now + PH_n is a multiple of the
  // cadence, so with the core's DAC delays (51 / 117 / 225 ticks) a word stamped T (a multiple of the
  // cadence) reaches the DAC at T + 1. PH_n = (delay - 1) mod 4D.
  parameter [7:0] PH_1 = 8'd2,
  parameter [7:0] PH_2 = 8'd4,
  parameter [7:0] PH_3 = 8'd0
) (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   log2d,
  input  wire [1:0]   chan_mask,
  input  wire [63:0]  time_now,      // device ticks (even), time of the current bus word
  input  wire [127:0] word,
  output wire         ready,
  output reg  [127:0] bus
);
  // log2d decoded into registers (it is static; timing: these gate the filter window enables)
  reg l1 = 1'b0, l2 = 1'b0, l3 = 1'b0, l0 = 1'b1;
  always @(posedge clk) begin l0 <= (log2d == 2'd0); l1 <= (log2d == 2'd1); l2 <= (log2d == 2'd2); l3 <= (log2d == 2'd3); end
  // phased time (low bits): tk == time_now + PH, registered (time_now advances by 2 per clock)
  reg  [7:0] ph = 8'd0;
  reg  [7:0] tk = 8'd0;
  always @(posedge clk) begin
    ph <= (log2d == 2'd1) ? PH_1 : (log2d == 2'd2) ? PH_2 : PH_3;
    tk <= time_now[7:0] + 8'd2 + ph;
  end
  wire [2:0] cnt = tk[3:1];          // clock count, locked to time
  // host-sample strobe: every clock (x2), every 2nd (x4), every 4th (x8), i.e. time_now % D == 0
  wire src_stb = l1 || (l2 && !cnt[0]) || (l3 && cnt[1:0] == 2'd0);
  wire one  = (chan_mask != 2'b11);
  wire sel1 = (chan_mask == 2'b10);
  // host sample index within the word: (time_now / D) mod 2 or 4
  wire [7:0]  hs  = tk >> log2d;
  wire [1:0]  idx = one ? hs[1:0] : {1'b0, hs[0]};
  reg  [127:0] w = 128'd0;
  wire        take = src_stb && (idx == 2'd0);
  assign ready = take;
  wire [127:0] cur = take ? word : w;
  reg  [31:0] s0, s1;   // sample for slot 0 / slot 1
  always @(*) begin
    if (!one) begin
      s0 = idx[0] ? cur[95:64]  : cur[31:0];
      s1 = idx[0] ? cur[127:96] : cur[63:32];
    end else begin
      case (idx)
        2'd0: s0 = cur[31:0];
        2'd1: s0 = cur[63:32];
        2'd2: s0 = cur[95:64];
        default: s0 = cur[127:96];
      endcase
      s1 = s0;
      if (sel1) s0 = 32'd0; else s1 = 32'd0;
    end
  end
  reg        sv;
  reg [31:0] sd0, sd1;
  always @(posedge clk) begin
    sv <= src_stb && !rst && !l0;
    if (src_stb) begin
      if (take) w <= word;
      sd0 <= s0; sd1 <= s1;
    end
  end

  // stage A (x8 only): in every 4 clocks, one output every 2 clocks
  // stage B (x4, x8): in every 2 clocks, one output every clock
  // stage F (all):    in every clock, 2 outputs per clock
  wire        a_v0, a_v1, b_v0, b_v1, f_v0, f_v1;
  wire [31:0] a_d0, a_d1, b_d0, b_d1;
  wire [63:0] f_d0, f_d1;
  wire        a_stb = l3 && !cnt[0];
  wire        b_in  = l3 ? a_v0 : l2 ? sv : 1'b0;
  wire        f_in  = l1 ? sv : b_v0;
  hb_int #(.SPC_OUT(1)) u_a0 (.clk(clk), .rst(rst), .in_valid(sv && l3), .in_data(sd0), .out_stb(a_stb), .out_ph(cnt[1]), .out_valid(a_v0), .out_data(a_d0));
  hb_int #(.SPC_OUT(1)) u_a1 (.clk(clk), .rst(rst), .in_valid(sv && l3), .in_data(sd1), .out_stb(a_stb), .out_ph(cnt[1]), .out_valid(a_v1), .out_data(a_d1));
  hb_int #(.SPC_OUT(1)) u_b0 (.clk(clk), .rst(rst), .in_valid(b_in), .in_data(l3 ? a_d0 : sd0), .out_stb(l2 || l3), .out_ph(cnt[0]), .out_valid(b_v0), .out_data(b_d0));
  hb_int #(.SPC_OUT(1)) u_b1 (.clk(clk), .rst(rst), .in_valid(b_in), .in_data(l3 ? a_d1 : sd1), .out_stb(l2 || l3), .out_ph(cnt[0]), .out_valid(b_v1), .out_data(b_d1));
  hb_int #(.SPC_OUT(2)) u_f0 (.clk(clk), .rst(rst), .in_valid(f_in), .in_data(l1 ? sd0 : b_d0), .out_stb(1'b0), .out_ph(1'b0), .out_valid(f_v0), .out_data(f_d0));
  hb_int #(.SPC_OUT(2)) u_f1 (.clk(clk), .rst(rst), .in_valid(f_in), .in_data(l1 ? sd1 : b_d1), .out_stb(1'b0), .out_ph(1'b0), .out_valid(f_v1), .out_data(f_d1));

  always @(posedge clk) begin
    if (rst) bus <= 128'd0;
    else if (f_v0) bus <= {f_d1[63:32], f_d0[63:32], f_d1[31:0], f_d0[31:0]};
  end
endmodule
`default_nettype wire
