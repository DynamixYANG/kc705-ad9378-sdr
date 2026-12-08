// Behavioral stand-in for the Xilinx XPM macro xpm_cdc_gray, for open-source simulation only.
// Vivado uses the real macro (with its bus-skew constraints); this file is never synthesized.
`timescale 1ns / 1ps
module xpm_cdc_gray #(
  parameter integer DEST_SYNC_FF = 4,
  parameter integer INIT_SYNC_FF = 0,
  parameter integer REG_OUTPUT = 0,
  parameter integer SIM_ASSERT_CHK = 0,
  parameter integer SIM_LOSSLESS_GRAY_CHK = 0,
  parameter integer WIDTH = 2
) (
  input  wire             src_clk,
  input  wire [WIDTH-1:0] src_in_bin,
  input  wire             dest_clk,
  output reg  [WIDTH-1:0] dest_out_bin
);
  reg [WIDTH-1:0] src_gray = 0;
  reg [WIDTH-1:0] sync [0:DEST_SYNC_FF-1];
  integer k;
  initial begin
    for (k = 0; k < DEST_SYNC_FF; k = k + 1) sync[k] = 0;
    dest_out_bin = 0;
  end
  always @(posedge src_clk) src_gray <= src_in_bin ^ (src_in_bin >> 1);
  function [WIDTH-1:0] g2b(input [WIDTH-1:0] g);
    integer j;
    begin
      g2b[WIDTH-1] = g[WIDTH-1];
      for (j = WIDTH - 2; j >= 0; j = j - 1) g2b[j] = g2b[j+1] ^ g[j];
    end
  endfunction
  always @(posedge dest_clk) begin
    sync[0] <= src_gray;
    for (k = 1; k < DEST_SYNC_FF; k = k + 1) sync[k] <= sync[k-1];
    dest_out_bin <= g2b(sync[DEST_SYNC_FF-1]);
  end
endmodule
