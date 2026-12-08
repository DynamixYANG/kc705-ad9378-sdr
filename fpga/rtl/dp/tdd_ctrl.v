// TDD controller (device clock). Frame counter in samples; Tx/ORx windows and PA/LNA pins.
// Windows are [on, off) in samples from frame start; on > off wraps around the frame end.
// SYNC_PPS restarts the frame on PPS. Disabled: pins follow GPIO_OUT. GPIO_POL inverts pins.
`timescale 1ns/1ps
`default_nettype none
module tdd_ctrl #(parameter SPC = 2) (
  input  wire        clk,
  input  wire        rst,
  input  wire        enable,
  input  wire        sync_pps,
  input  wire        pps,
  input  wire [31:0] frame_len,
  input  wire [31:0] tx_on,  tx_off,
  input  wire [31:0] orx_on, orx_off,
  input  wire [31:0] pa_on,  pa_off,
  input  wire [31:0] lna_on, lna_off,
  input  wire [31:0] gpio_out,
  input  wire [31:0] gpio_pol,
  output reg         tx_win,      // Tx window (gate for the Tx path if wanted)
  output reg         orx_win,
  output reg  [3:0]  pins         // {lna, pa, orx_en, tx_en} after polarity
);
  reg  [31:0] pos;
  reg         armed;
  function inwin(input [31:0] p, input [31:0] on, input [31:0] off);
    inwin = (on <= off) ? (p >= on && p < off) : (p >= on || p < off);
  endfunction
  always @(posedge clk) begin
    if (rst || !enable) begin
      pos <= 0;
      armed <= sync_pps;
      tx_win <= 0; orx_win <= 0;
      pins <= gpio_out[3:0] ^ gpio_pol[3:0];
    end else begin
      if (armed) begin
        if (pps) begin armed <= 0; pos <= SPC; end
      end else if (sync_pps && pps) begin
        pos <= SPC;
      end else begin
        pos <= (pos + SPC >= frame_len) ? (pos + SPC - frame_len) : pos + SPC;
      end
      tx_win  <= !armed && inwin(pos, tx_on, tx_off);
      orx_win <= !armed && inwin(pos, orx_on, orx_off);
      pins    <= {(!armed && inwin(pos, lna_on, lna_off)), (!armed && inwin(pos, pa_on, pa_off)),
                  (!armed && inwin(pos, orx_on, orx_off)), (!armed && inwin(pos, tx_on, tx_off))} ^ gpio_pol[3:0];
    end
  end
endmodule
`default_nettype wire
