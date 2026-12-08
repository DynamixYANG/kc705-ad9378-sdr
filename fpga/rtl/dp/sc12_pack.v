// sc16 -> sc12 gearbox: 4 input words (16 complex samples) -> 3 output words.
// Each 32-bit sc16 sample {Q[15:0], I[15:0]} becomes 24 bits {Q[15:4], I[15:4]};
// sample k of a 96-bit group sits at bits 24k+23:24k (docs/protocol.md).
// Valid-only (no back-pressure): the ORx sample stream cannot stall.
// rst re-aligns the gearbox; assert it at stream start.
`timescale 1ns/1ps
`default_nettype none
module sc12_pack (
  input  wire         clk,
  input  wire         rst,
  input  wire [127:0] s_data,
  input  wire         s_valid,
  output reg  [127:0] m_data,
  output reg          m_valid
);
  function [95:0] compress(input [127:0] w);
    integer i;
    begin
      for (i = 0; i < 4; i = i + 1)
        compress[24*i +: 24] = {w[32*i+20 +: 12], w[32*i+4 +: 12]};
    end
  endfunction

  wire [95:0] c = compress(s_data);
  reg  [1:0]  phase;
  reg  [95:0] hold;

  always @(posedge clk) begin
    m_valid <= 1'b0;
    if (rst) begin
      phase <= 2'd0;
    end else if (s_valid) begin
      phase <= phase + 2'd1;
      case (phase)
        2'd0: hold[95:0] <= c;
        2'd1: begin m_data <= {c[31:0], hold[95:0]};  hold[63:0] <= c[95:32]; m_valid <= 1'b1; end
        2'd2: begin m_data <= {c[63:0], hold[63:0]};  hold[31:0] <= c[95:64]; m_valid <= 1'b1; end
        2'd3: begin m_data <= {c[95:0], hold[31:0]};  m_valid <= 1'b1; end
      endcase
    end
  end
endmodule
`default_nettype wire
