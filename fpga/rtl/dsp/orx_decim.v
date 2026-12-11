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
  parameter [63:0] LAT_1 = 64'd41,
  parameter [63:0] LAT_2 = 64'd101,
  parameter [63:0] LAT_3 = 64'd199,
  // output words start on samples stamped GRID mod 4D: the DAC times of the Tx interpolator's word
  // starts (tx_interp PH_n), so a digital loopback capture lines up with what was played
  parameter [7:0]  GRID = 8'd1,
  // decimation phase: stages 2 and 3 keep the samples arriving when bus_t[1] == PH_2 / bus_t[2] == PH_3,
  // which puts the output samples on stamps == GRID mod D (test_resample.py, test_dp_core.py)
  parameter        PH_2 = 1'b0,
  parameter        PH_3 = 1'b0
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
  // stage 1 pairs {this clock's t, last clock's t+1}: one tick later than the bus pairing, so the
  // output samples sit on odd ticks like the Tx interpolator's (its delays are odd)
  reg  [31:0] prev_hi = 32'd0;
  always @(posedge clk) prev_hi <= bus[95:64];
  hb_dec #(.SPC_IN(2)) u_s1 (.clk(clk), .rst(rst), .in_valid(1'b1), .in_data({bus[31:0], prev_hi}), .in_ph(1'b1),
                              .out_valid(v1), .out_data(d1));
  hb_dec #(.SPC_IN(1)) u_s2 (.clk(clk), .rst(rst), .in_valid(v1), .in_data(d1), .in_ph(bus_t[1] == PH_2),
                              .out_valid(v2), .out_data(d2));
  hb_dec #(.SPC_IN(1)) u_s3 (.clk(clk), .rst(rst), .in_valid(v2), .in_data(d2), .in_ph(bus_t[2] == PH_3),
                              .out_valid(v3), .out_data(d3));

  // log2d is static: decode it into registers; the stage select is registered once (data and its
  // time move together, so the timestamps are unchanged)
  reg         m1 = 1'b0, m2 = 1'b0, m0 = 1'b1;
  reg  [63:0] lat = LAT_3;
  reg  [7:0]  gk = 8'd0, gm = 8'd31;   // word grid: (stamp - gk) mod (gm + 1) == 0
  always @(posedge clk) begin
    m0  <= (log2d == 2'd0);
    m1  <= (log2d == 2'd1);
    m2  <= (log2d == 2'd2);
    lat <= (log2d == 2'd1) ? LAT_1 : (log2d == 2'd2) ? LAT_2 : LAT_3;
    gk  <= GRID + lat[7:0];
    gm  <= (log2d == 2'd1) ? 8'd7 : (log2d == 2'd2) ? 8'd15 : 8'd31;
  end
  (* max_fanout = 32 *) reg sv = 1'b0;
  reg  [31:0] sd = 32'd0;
  reg  [63:0] st = 64'd0;
  reg         sa = 1'b0;     // st is on the word grid
  always @(posedge clk) begin
    sv <= m1 ? v1 : m2 ? v2 : v3;
    sd <= m1 ? d1 : m2 ? d2 : d3;
    st <= bus_t - lat;
    sa <= ((bus_t[7:0] - gk) & gm) == 8'd0;
  end

  reg [1:0]  n;
  reg [95:0] acc;
  reg [63:0] acc_t;
  always @(posedge clk) begin
    valid <= 1'b0;
    if (rst || m0) begin
      n <= 2'd0;
    end else if (sv && (n != 2'd0 || sa)) begin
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
