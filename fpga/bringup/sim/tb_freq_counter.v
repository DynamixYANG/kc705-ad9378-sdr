// Testbench for bringup_freq_counter: run with sim/run_sim.sh (Icarus Verilog).
`timescale 1ps / 1ps
module tb;
  localparam integer REF_HZ = 100000;     // short gate for simulation: 1 ms at 100 MHz
  reg aclk = 0, aresetn = 0;
  always #5000 aclk = ~aclk;              // 100 MHz

  // measured inputs
  reg c245 = 0, c156 = 0, c200 = 0, sysref = 0;
  always #2035 c245 = ~c245;              // 245.70 MHz (4.070 ns period)
  always #3200 c156 = ~c156;              // 156.25 MHz
  always #2500 c200 = ~c200;              // 200 MHz

  reg  [11:0] awaddr = 0, araddr = 0;
  reg         awvalid = 0, wvalid = 0, arvalid = 0;
  reg  [31:0] wdata = 0;
  wire        awready, wready, bvalid, arready, rvalid;
  wire [31:0] rdata;
  wire [1:0]  bresp, rresp;

  bringup_freq_counter #(.NUM_CH(5), .REF_HZ(REF_HZ)) dut (
    .s_axi_aclk(aclk), .s_axi_aresetn(aresetn),
    .s_axi_awaddr(awaddr), .s_axi_awvalid(awvalid), .s_axi_awready(awready),
    .s_axi_wdata(wdata), .s_axi_wstrb(4'hF), .s_axi_wvalid(wvalid), .s_axi_wready(wready),
    .s_axi_bresp(bresp), .s_axi_bvalid(bvalid), .s_axi_bready(1'b1),
    .s_axi_araddr(araddr), .s_axi_arvalid(arvalid), .s_axi_arready(arready),
    .s_axi_rdata(rdata), .s_axi_rresp(rresp), .s_axi_rvalid(rvalid), .s_axi_rready(1'b1),
    .build_time(32'h12345678),
    .meas_clk({1'b0, sysref, c200, c156, c245})
  );

  task axi_wr(input [11:0] a, input [31:0] d);
    begin
      @(posedge aclk); awaddr <= a; wdata <= d; awvalid <= 1; wvalid <= 1;
      fork
        begin wait (awready); @(posedge aclk); awvalid <= 0; end
        begin wait (wready);  @(posedge aclk); wvalid <= 0; end
      join
      wait (bvalid); @(posedge aclk);
    end
  endtask

  task axi_rd(input [11:0] a, output [31:0] d);
    begin
      @(posedge aclk); araddr <= a; arvalid <= 1;
      wait (arready); @(posedge aclk); arvalid <= 0;
      wait (rvalid); d = rdata; @(posedge aclk);
    end
  endtask

  integer errors = 0;
  task expect_range(input [8*16-1:0] name, input [31:0] v, input [31:0] lo, input [31:0] hi);
    begin
      if (v < lo || v > hi) begin
        $display("FAIL %0s = %0d, expected %0d..%0d", name, v, lo, hi); errors = errors + 1;
      end else
        $display("ok   %0s = %0d", name, v);
    end
  endtask

  reg [31:0] v, g0, lo, hi;
  integer k;
  initial begin
    repeat (20) @(posedge aclk);
    aresetn = 1;
    axi_rd(12'h000, v); expect_range("BLOCK_ID", v, 32'h42520001, 32'h42520001);
    axi_rd(12'h004, v); expect_range("DEVICE_ID", v, 32'h4B373035, 32'h4B373035);
    axi_rd(12'h008, v); expect_range("BUILD_TIME", v, 32'h12345678, 32'h12345678);
    axi_rd(12'h010, v); expect_range("NUM_CH", v, 5, 5);
    axi_wr(12'h00C, 32'hCAFEF00D);
    axi_rd(12'h00C, v); expect_range("SCRATCH", v, 32'hCAFEF00D, 32'hCAFEF00D);
    axi_rd(12'h014, v); expect_range("GATE_CYCLES", v, REF_HZ, REF_HZ);
    // shorten the gate to 10 us (1000 AXI clocks)
    axi_wr(12'h014, 1000);
    axi_rd(12'h018, g0);
    // wait for two full gates so FREQ covers a whole window at the new length
    v = g0; while (v < g0 + 3) axi_rd(12'h018, v);
    // SYSREF N-shot: 4 pulses, 1 MHz
    for (k = 0; k < 4; k = k + 1) begin #500000 sysref = 1; #500000 sysref = 0; end
    axi_rd(12'h040, v); expect_range("FREQ0 245.7M", v, 2455, 2459);   // 10 us * 245.7 MHz
    axi_rd(12'h044, v); expect_range("FREQ1 156.25M", v, 1561, 1564);
    axi_rd(12'h048, v); expect_range("FREQ2 200M", v, 1999, 2001);
    axi_rd(12'h050, v); expect_range("FREQ4 absent", v, 0, 0);
    repeat (10) @(posedge aclk);
    axi_rd(12'h08C, v); expect_range("TOTAL3 sysref", v, 4, 4);
    axi_rd(12'h090, v); expect_range("TOTAL4 absent", v, 0, 0);
    axi_rd(12'h020, lo); axi_rd(12'h024, hi);
    expect_range("UPTIME_HI", hi, 0, 0);
    if (lo == 0) begin $display("FAIL uptime"); errors = errors + 1; end
    axi_wr(12'h014, 5);
    axi_rd(12'h014, v); expect_range("GATE clamp", v, 1000, 1000);
    if (errors == 0) $display("PASS"); else $display("FAILED with %0d errors", errors);
    $finish;
  end
endmodule
