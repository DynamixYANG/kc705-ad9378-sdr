// ORx decimation by 2^log2d (1, 2, 4, 8) with cascaded halfbands, ORx stream slot 0 only.
// Input : the JESD sample bus (SPC = 2): {ch1 t+1, ch0 t+1, ch1 t, ch0 t}, bus_t = time of ch0 t.
// Output: 1-channel stream words {s t+3D, s t+2D, s t+D, s t} with the time of the first sample, for
//         orx_packetizer / the burst engine with chan_mask = 01 and DECIM_LOG2 = log2d.
// Sample times are corrected for the filter group delay and pipeline latency (LAT_n, in device ticks),
// so a timestamp is the time the sample was at the ADC to within one output sample.
// log2d = 0 is not handled here (the core uses iq_pack directly).
`timescale 1ns/1ps
`default_nettype none
module orx_decim #(
  parameter [63:0] LAT_1 = 64'd31,
  parameter [63:0] LAT_2 = 64'd79,
  parameter [63:0] LAT_3 = 64'd167
) (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   log2d,
  input  wire [127:0] bus,
  input  wire [63:0]  bus_t,
  output reg  [127:0] data,
  output reg          valid,
  output reg  [63:0]  data_t
);
  wire        v1, v2, v3;
  wire [31:0] d1, d2, d3;
  hb_dec #(.SPC_IN(2)) u_s1 (.clk(clk), .rst(rst), .in_valid(1'b1), .in_data({bus[95:64], bus[31:0]}),
                              .out_valid(v1), .out_data(d1));
  hb_dec #(.SPC_IN(1)) u_s2 (.clk(clk), .rst(rst), .in_valid(v1), .in_data(d1), .out_valid(v2), .out_data(d2));
  hb_dec #(.SPC_IN(1)) u_s3 (.clk(clk), .rst(rst), .in_valid(v2), .in_data(d2), .out_valid(v3), .out_data(d3));

  wire        sv = (log2d == 2'd1) ? v1 : (log2d == 2'd2) ? v2 : v3;
  wire [31:0] sd = (log2d == 2'd1) ? d1 : (log2d == 2'd2) ? d2 : d3;
  wire [63:0] st = bus_t - ((log2d == 2'd1) ? LAT_1 : (log2d == 2'd2) ? LAT_2 : LAT_3);

  reg [1:0]  n;
  reg [95:0] acc;
  reg [63:0] acc_t;
  always @(posedge clk) begin
    valid <= 1'b0;
    if (rst || log2d == 2'd0) begin
      n <= 2'd0;
    end else if (sv) begin
      n <= n + 2'd1;
      case (n)
        2'd0: begin acc[31:0] <= sd; acc_t <= st; end
        2'd1: acc[63:32] <= sd;
        2'd2: acc[95:64] <= sd;
        default: begin data <= {sd, acc}; data_t <= acc_t; valid <= 1'b1; end
      endcase
    end
  end
endmodule
`default_nettype wire
