// Testbench: axi_lcd1602 + lcd1602 against a behavioural HD44780 model (4-bit, write only).
`timescale 1ns / 1ps
module tb_lcd;
  reg clk = 0, rstn = 0;
  always #50 clk = ~clk;   // 10 MHz: 1 us = 10 clocks

  reg  [11:0] awaddr = 0, araddr = 0;
  reg         awvalid = 0, wvalid = 0, bready = 1, arvalid = 0, rready = 1;
  reg  [31:0] wdata = 0;
  reg  [3:0]  wstrb = 4'hF;
  wire        awready, wready, bvalid, arready, rvalid;
  wire [31:0] rdata;
  wire [1:0]  bresp, rresp;
  wire [3:0]  db;
  wire        e, rs, rw;

  axi_lcd1602 #(.CLK_HZ(10000000), .POWERUP_US(1000)) dut (
    .s_axi_aclk(clk), .s_axi_aresetn(rstn),
    .s_axi_awaddr(awaddr), .s_axi_awvalid(awvalid), .s_axi_awready(awready),
    .s_axi_wdata(wdata), .s_axi_wstrb(wstrb), .s_axi_wvalid(wvalid), .s_axi_wready(wready),
    .s_axi_bresp(bresp), .s_axi_bvalid(bvalid), .s_axi_bready(bready),
    .s_axi_araddr(araddr), .s_axi_arvalid(arvalid), .s_axi_arready(arready),
    .s_axi_rdata(rdata), .s_axi_rresp(rresp), .s_axi_rvalid(rvalid), .s_axi_rready(rready),
    .lcd_db(db), .lcd_e(e), .lcd_rs(rs), .lcd_rw(rw));

  // ---------------- HD44780 model
  reg [7:0] ddram [0:127];
  reg [6:0] ac = 0;
  reg       four_bit = 0, have_hi = 0, disp_on = 0, two_line = 0;
  reg [3:0] hi;
  integer   n_init_nib = 0, errors = 0, i;
  time      t_rise, t_last_fall = 0;
  always @(posedge e) begin
    t_rise = $time;
    if ($time - t_last_fall < 1000) begin $display("ERROR: E cycle < 1 us"); errors = errors + 1; end
  end
  task automatic exec(input r, input [7:0] v);
    begin
      if (r) begin ddram[ac] = v; ac = ac + 1; end
      else if (v == 8'h01) begin for (i = 0; i < 128; i = i + 1) ddram[i] = 8'h20; ac = 0; end
      else if (v[7]) ac = v[6:0];
      else if (v[7:4] == 4'h2) begin four_bit = 1; two_line = v[3]; end
      else if (v[7:3] == 5'b00001) disp_on = v[2];
    end
  endtask
  always @(negedge e) if (rstn) begin
    t_last_fall = $time;
    if ($time - t_rise < 450) begin $display("ERROR: E high < 450 ns"); errors = errors + 1; end
    if (rw) begin $display("ERROR: RW high"); errors = errors + 1; end
    if (!four_bit) begin            // 8-bit mode: only DB7..4 wired, one transfer per command
      n_init_nib = n_init_nib + 1;
      exec(rs, {db, 4'h0});
    end else if (!have_hi) begin hi = db; have_hi = 1; end
    else begin have_hi = 0; exec(rs, {hi, db}); end
  end

  function [8*16-1:0] line(input integer base);
    integer k;
    begin for (k = 0; k < 16; k = k + 1) line[8*(15-k) +: 8] = ddram[base + k]; end
  endfunction

  task axi_wr(input [11:0] a, input [31:0] d);
    begin
      @(posedge clk); awaddr <= a; awvalid <= 1; wdata <= d; wvalid <= 1;
      fork
        begin wait (awready); @(posedge clk); awvalid <= 0; end
        begin wait (wready);  @(posedge clk); wvalid <= 0; end
      join
      wait (bvalid); @(posedge clk);
    end
  endtask
  task axi_rd(input [11:0] a, output [31:0] d);
    begin
      @(posedge clk); araddr <= a; arvalid <= 1;
      wait (arready); @(posedge clk); arvalid <= 0;
      wait (rvalid); d = rdata; @(posedge clk);
    end
  endtask
  task put(input integer ln, input [8*16-1:0] s);   // s: leftmost char in the top byte
    integer w, k; reg [31:0] v;
    begin
      for (w = 0; w < 4; w = w + 1) begin
        for (k = 0; k < 4; k = k + 1) v[8*k +: 8] = s[8*(15 - (4*w + k)) +: 8];
        axi_wr(12'h10 + 16*ln + 4*w, v);
      end
    end
  endtask
  task check(input [8*16-1:0] l1, input [8*16-1:0] l2);
    begin
      if (line(0) !== l1 || line(64) !== l2) begin
        $display("ERROR: display \"%s\" / \"%s\", expected \"%s\" / \"%s\"", line(0), line(64), l1, l2);
        errors = errors + 1;
      end else $display("display \"%s\" / \"%s\"", line(0), line(64));
    end
  endtask

  reg [31:0] r;
  initial begin
    for (i = 0; i < 128; i = i + 1) ddram[i] = 8'hxx;
    #1000 rstn = 1;
    axi_rd(12'h000, r); if (r !== 32'h4C434431) begin $display("ERROR: ID %h", r); errors = errors + 1; end
    axi_rd(12'h004, r); if (r[0] !== 1'b0) begin $display("ERROR: ready before init"); errors = errors + 1; end
    #12_000_000;   // power-up 1 ms + init ~7.5 ms + refresh
    axi_rd(12'h004, r); if (r[0] !== 1'b1) begin $display("ERROR: not ready"); errors = errors + 1; end
    if (!four_bit || !two_line || !disp_on || n_init_nib != 4) begin
      $display("ERROR: init four_bit=%0d two_line=%0d disp_on=%0d nibbles=%0d", four_bit, two_line, disp_on, n_init_nib);
      errors = errors + 1;
    end
    check("KC705 bring-up  ", "                ");
    put(0, "9528 PLL1- PLL2L");
    put(1, "9378 OK  SPI OK ");
    wstrb = 4'b0001; axi_wr(12'h02C, 32'h00000021); wstrb = 4'hF;   // '!' into char 28 only
    axi_rd(12'h014, r); if (r !== 32'h4C4C5020) begin $display("ERROR: TEXT[1] readback %h", r); errors = errors + 1; end
    #4_000_000;
    check("9528 PLL1- PLL2L", "9378 OK  SPI!OK ");
    axi_wr(12'h004, 32'h1);                      // reinit
    #20_000;
    axi_rd(12'h004, r); if (r[0] !== 1'b0) begin $display("ERROR: reinit did not clear ready"); errors = errors + 1; end
    #12_000_000;
    check("9528 PLL1- PLL2L", "9378 OK  SPI!OK ");
    if (errors == 0) $display("PASS"); else $display("FAIL (%0d errors)", errors);
    $finish;
  end
endmodule
