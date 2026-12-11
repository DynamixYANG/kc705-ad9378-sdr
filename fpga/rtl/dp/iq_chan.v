// Channel packing between the JESD sample bus and the 128-bit stream word (docs/protocol.md).
// JESD bus per device clock (SPC = 2): {ch1 t+1, ch0 t+1, ch1 t, ch0 t}, 32-bit {Q,I} samples.
// Stream word, 2 channels: the same layout. 1 channel: {s t+3, s t+2, s t+1, s t} of that channel.
`timescale 1ns/1ps
`default_nettype none

// ORx: bus -> stream words, with the timestamp of the word's first sample.
module iq_pack (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   chan_mask,
  input  wire [127:0] bus,           // samples at time bus_t, bus_t+1
  input  wire [63:0]  bus_t,
  output reg  [127:0] data,
  output reg          valid,
  output reg  [63:0]  data_t
);
  wire        one = (chan_mask != 2'b11);
  wire        sel = (chan_mask == 2'b10);
  wire [63:0] two = sel ? {bus[127:96], bus[63:32]} : {bus[95:64], bus[31:0]};  // {t+1, t}
  reg  [63:0] lo;
  reg  [63:0] lo_t;
  reg         ph;
  always @(posedge clk) begin
    valid <= 1'b0;
    if (rst) begin
      ph <= 1'b0;
    end else if (!one) begin
      data <= bus; data_t <= bus_t; valid <= 1'b1;
    end else begin
      // pair clocks on 4-sample boundaries so word timestamps are multiples of 4
      if (!ph) begin
        if (bus_t[1] == 1'b0) begin lo <= two; lo_t <= bus_t; ph <= 1'b1; end
      end else begin
        data <= {two, lo}; data_t <= lo_t; valid <= 1'b1; ph <= 1'b0;
      end
    end
  end
endmodule

// Tx: stream words -> bus. ready is the take strobe (one word per clock, or every other clock
// with one channel). Output is registered: bus at cycle c+1 is the word taken at cycle c.
module iq_unpack (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   chan_mask,
  input  wire [63:0]  time_now,      // used to keep 1-channel words on 4-sample boundaries
  input  wire [127:0] data,
  output wire         ready,
  output reg  [127:0] bus
);
  wire        one = (chan_mask != 2'b11);
  wire        sel = (chan_mask == 2'b10);
  reg  [63:0] hi;
  // 1 channel: take on cycles whose DAC time is a multiple of 4. The DAC time is time_now + 4 (this
  // register and the core's dac_bus register), a multiple of 4 when time_now[1] = 0.
  wire        tphase = !time_now[1];
  assign ready = !one || tphase;
  function [127:0] place(input [63:0] p);   // p = {s t+1, s t}
    place = sel ? {p[63:32], 32'd0, p[31:0], 32'd0} : {32'd0, p[63:32], 32'd0, p[31:0]};
  endfunction
  always @(posedge clk) begin
    if (rst) begin
      bus <= 128'd0;
    end else if (!one) begin
      bus <= data;
    end else if (ready) begin
      bus <= place(data[63:0]);
      hi  <= data[127:64];
    end else begin
      bus <= place(hi);
    end
  end
endmodule
`default_nettype wire
