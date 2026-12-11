// KC705 16x2 character LCD (HD44780, 4-bit bus, write only), refreshed continuously from a text source.
// lcd[3:0] = DB4..DB7, lcd[4] = RW (held 0), lcd[5] = RS, lcd[6] = E (same order as axi_gpio_lcd).
// The text is read one character at a time: char_idx 0..15 = line 1, 16..31 = line 2; char_in is
// sampled at least 50 us after char_idx changes (a registered text source is fine). One full rewrite takes about 3.5 ms.
`timescale 1ns/1ps
`default_nettype none
module lcd_hd44780 #(
  parameter CLK_HZ = 250000000
) (
  input  wire       clk,
  input  wire       rst,
  output reg  [4:0] char_idx = 5'd0,
  input  wire [7:0] char_in,
  output wire [6:0] lcd
);
  localparam integer US = (CLK_HZ / 1000000) < 1 ? 1 : CLK_HZ / 1000000;
  function [31:0] us; input integer n; us = n * US; endfunction

  // initialisation (HD44780 datasheet, 4-bit): {is_nibble, rs, value, wait in us}
  localparam NINIT = 9;
  reg [3:0]  ii = 4'd0;
  // {is_nibble, value[7:0], wait_us[13:0]}
  function [22:0] init_rom;
    input [3:0] i;
    case (i)
      4'd0: init_rom = {1'b1, 8'h03, 14'd5000};
      4'd1: init_rom = {1'b1, 8'h03, 14'd200};
      4'd2: init_rom = {1'b1, 8'h03, 14'd200};
      4'd3: init_rom = {1'b1, 8'h02, 14'd200};
      4'd4: init_rom = {1'b0, 8'h28, 14'd60};     // 4-bit, 2 lines, 5x8
      4'd5: init_rom = {1'b0, 8'h0C, 14'd60};     // display on, no cursor
      4'd6: init_rom = {1'b0, 8'h01, 14'd2000};   // clear
      default: init_rom = {1'b0, 8'h06, 14'd60};  // entry mode: increment
    endcase
  endfunction
  wire [22:0] init_e    = init_rom(ii);
  wire [8:0]  init_op   = init_e[22:14];
  // wait in clocks, registered (timing): ii is stable long before the next S_NEXT reads it
  reg  [31:0] init_wait_clk = 32'd0;
  always @(posedge clk) init_wait_clk <= init_e[13:0] * US;

  localparam S_POWER = 3'd0, S_NEXT = 3'd1, S_SETUP = 3'd2, S_EHI = 3'd3, S_ELO = 3'd4, S_WAIT = 3'd5;
  reg [2:0]  st = S_POWER;
  reg [31:0] cnt = 32'd0;
  reg        init_done = 1'b0;
  reg [5:0]  pos = 6'd0;           // 0: 0x80, 1..16 line 1, 17: 0xC0, 18..33 line 2
  reg        rs = 1'b0, hi = 1'b1, single = 1'b0;
  reg [7:0]  val = 8'd0;
  reg [31:0] wait_after = 32'd0;
  reg [3:0]  db = 4'd0;
  reg        e = 1'b0, rs_o = 1'b0;
  assign lcd = {e, rs_o, 1'b0, db};

  always @(posedge clk) begin
    if (rst) begin
      st <= S_POWER; cnt <= 0; init_done <= 1'b0; ii <= 0; pos <= 0; e <= 1'b0; db <= 0; rs_o <= 1'b0;
      char_idx <= 0;
    end else case (st)
      S_POWER: begin                      // > 40 ms after power-up
        if (cnt >= us(50000)) begin cnt <= 0; st <= S_NEXT; end else cnt <= cnt + 1;
      end
      S_NEXT: begin
        if (!init_done) begin
          single <= init_op[8]; rs <= 1'b0; val <= init_op[7:0]; wait_after <= init_wait_clk;
          if (ii == NINIT - 2) init_done <= 1'b1;
          ii <= ii + 1;
        end else begin
          single <= 1'b0; wait_after <= us(50);
          if (pos == 6'd0)       begin rs <= 1'b0; val <= 8'h80; end
          else if (pos == 6'd17) begin rs <= 1'b0; val <= 8'hC0; end
          else                   begin rs <= 1'b1; val <= char_in; end
          pos <= (pos == 6'd33) ? 6'd0 : pos + 1;
        end
        hi <= 1'b1; cnt <= 0; st <= S_SETUP;
      end
      S_SETUP: begin                      // RS and data settle before E (tAS 40 ns)
        rs_o <= rs; db <= (single || !hi) ? val[3:0] : val[7:4]; e <= 1'b0;
        if (cnt >= us(1)) begin cnt <= 0; st <= S_EHI; end else cnt <= cnt + 1;
      end
      S_EHI: begin                        // E high >= 230 ns
        e <= 1'b1;
        if (cnt >= us(1)) begin cnt <= 0; st <= S_ELO; end else cnt <= cnt + 1;
      end
      S_ELO: begin                        // data held after E falls
        e <= 1'b0;
        if (cnt >= us(1)) begin
          cnt <= 0;
          if (!single && hi) begin hi <= 1'b0; st <= S_SETUP; end
          else begin
            st <= S_WAIT;
            // ask for the character of the next data position now (pos already points at it): the text
            // source has the whole wait (>= 50 us) to settle, so it may be registered
            char_idx <= (pos >= 6'd18) ? pos - 6'd2 : (pos >= 6'd1 && pos <= 6'd16) ? pos - 6'd1 : 5'd0;
          end
        end else cnt <= cnt + 1;
      end
      default: begin                      // command / write execution time
        if (cnt >= wait_after) begin cnt <= 0; st <= S_NEXT; end
        else cnt <= cnt + 1;
      end
    endcase
  end
endmodule
`default_nettype wire
