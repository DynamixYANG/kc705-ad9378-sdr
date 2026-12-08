// sc12 -> sc16 gearbox with AXI-Stream handshakes: 3 input words -> 4 output words.
// Output sample = {Q12, 4'b0, I12, 4'b0} (sc12 << 4). rst re-aligns (assert at burst start).
// Tags: s_tuser[0] (first word of a burst) moves to the first output word that follows it;
// s_tuser[1] (last word of a burst) moves to the output word that empties the gearbox.
// Bursts must be a multiple of 3 input words (48 bytes) for the tags to land exactly.
`timescale 1ns/1ps
`default_nettype none
module sc12_unpack (
  input  wire         clk,
  input  wire         rst,
  input  wire [127:0] s_tdata,
  input  wire [1:0]   s_tuser,
  input  wire         s_tvalid,
  output wire         s_tready,
  output wire [127:0] m_tdata,
  output wire [1:0]   m_tuser,
  output wire         m_tvalid,
  input  wire         m_tready
);
  function [127:0] expand(input [95:0] g);
    integer i;
    begin
      for (i = 0; i < 4; i = i + 1)
        expand[32*i +: 32] = {g[24*i+12 +: 12], 4'd0, g[24*i +: 12], 4'd0};
    end
  endfunction

  // Holding register: up to 224 valid bits, consumed 96 at a time.
  reg [223:0] h;
  reg [7:0]   n;        // valid bits in h (multiple of 32)

  assign m_tvalid = (n >= 8'd96);
  assign m_tdata  = expand(h[95:0]);
  wire   take_out = m_tvalid && m_tready;
  wire [7:0] n_after = take_out ? n - 8'd96 : n;
  assign s_tready = (n_after <= 8'd96);   // room for 128 more bits
  wire   take_in  = s_tvalid && s_tready;

  wire [223:0] h_shift = take_out ? (h >> 96) : h;

  reg first_pend, last_pend;
  assign m_tuser = {last_pend && (n == 8'd96), first_pend};
  always @(posedge clk) begin
    if (rst) begin
      first_pend <= 1'b0;
      last_pend  <= 1'b0;
    end else begin
      first_pend <= (first_pend && !take_out) || (take_in && s_tuser[0]);
      last_pend  <= (last_pend && !(take_out && m_tuser[1])) || (take_in && s_tuser[1]);
    end
  end

  always @(posedge clk) begin
    if (rst) begin
      n <= 8'd0;
      h <= 224'd0;
    end else begin
      if (take_in)
        h <= h_shift | ({96'd0, s_tdata} << n_after);
      else
        h <= h_shift;
      n <= n_after + (take_in ? 8'd128 : 8'd0);
    end
  end
endmodule
`default_nettype wire
