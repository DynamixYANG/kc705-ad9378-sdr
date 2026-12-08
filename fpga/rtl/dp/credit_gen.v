// Tx credit packets for the UDP transport (docs/protocol.md, "Tx credits"), pkt_clk.
// Every `interval` consumed Tx packets (and at least every ~1 ms while Tx is enabled, so a lost
// credit cannot stall the host) emit a 2-beat TX_CREDIT packet: seq = last Tx seq accepted into the
// FIFO, credit = free Tx FIFO bytes.
`timescale 1ns/1ps
`default_nettype none
module credit_gen #(
  parameter KEEPALIVE_CYCLES = 250000   // 1 ms at 250 MHz
) (
  input  wire         clk,
  input  wire         rst,
  input  wire         enable,           // Tx enabled and SFP is the active transport
  input  wire [31:0]  interval,
  input  wire         consumed,         // pulse per Tx packet consumed (pkt_clk)
  input  wire [31:0]  last_seq,
  input  wire [31:0]  fifo_level,
  input  wire [31:0]  fifo_size,
  output wire [127:0] m_axis_tdata,
  output wire         m_axis_tvalid,
  input  wire         m_axis_tready,
  output wire         m_axis_tlast
);
  reg  [31:0] cnt;
  reg  [31:0] ka;
  reg         pend;
  reg         beat;          // 0: header beat 0, 1: header beat 1
  reg  [31:0] s_seq, s_credit;

  wire [31:0] w0 = {16'hC705, 16'h0001};
  wire [31:0] w1 = {12'd0, 4'b0000, 8'd0, 4'd0, 4'd2};   // type TX_CREDIT
  assign m_axis_tvalid = pend;
  assign m_axis_tlast  = beat;
  assign m_axis_tdata  = beat ? {32'd0, s_credit, 64'd0} : {32'd0, s_seq, w1, w0};

  always @(posedge clk) begin
    if (rst || !enable) begin
      cnt <= 0; ka <= 0; pend <= 0; beat <= 0;
    end else begin
      if (consumed) cnt <= cnt + 1;
      ka <= ka + 1;
      if (!pend && ((cnt >= interval && interval != 0) || ka >= KEEPALIVE_CYCLES)) begin
        pend     <= 1'b1;
        beat     <= 1'b0;
        s_seq    <= last_seq;
        s_credit <= fifo_size - fifo_level;
        cnt      <= consumed ? 32'd1 : 32'd0;
        ka       <= 0;
      end
      if (pend && m_axis_tready) begin
        if (beat) pend <= 1'b0;
        beat <= ~beat;
      end
    end
  end
endmodule
`default_nettype wire
