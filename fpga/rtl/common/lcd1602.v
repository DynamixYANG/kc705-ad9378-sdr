// HD44780-compatible 16x2 character LCD driver (KC705 on-board LCD, 4-bit bus, write only).
//
// Shared by the bring-up image (fpga/bringup, text written by MicroBlaze through axi_lcd1602)
// and usable from any design that wants a status display: drive `text` from hardware status
// (for example JESD link state) and the panel follows it, no processor needed.
//
//   text[8*i +: 8] = character i; i = 0..15 is line 1, i = 16..31 is line 2 (ASCII).
//
// After power-up the core waits 50 ms, runs the 4-bit initialisation sequence, then rewrites both
// lines from `text` in a loop (about 1.7 ms per full screen), so changes appear without any
// handshake. `reinit` (one clock pulse) repeats the initialisation, e.g. after the panel was
// unplugged. RW is tied low: the busy flag is never read, fixed delays cover every command.
`timescale 1ns / 1ps
`default_nettype none

module lcd1602 #(
  parameter integer CLK_HZ = 100000000,
  parameter integer POWERUP_US = 50000     // HD44780: wait > 40 ms after Vcc rises
) (
  input  wire         clk,
  input  wire         rst,
  input  wire         reinit,
  input  wire [255:0] text,

  output reg  [3:0]   lcd_db,
  output reg          lcd_e,
  output reg          lcd_rs,
  output wire         lcd_rw,
  output reg          ready          // init done, refreshing
);

  assign lcd_rw = 1'b0;

  localparam integer US_DIV = (CLK_HZ / 1000000) < 1 ? 1 : (CLK_HZ / 1000000);

  // ---------------------------------------------------------------- 1 us tick
  reg [15:0] pre;
  reg        us_tick;
  always @(posedge clk) begin
    if (rst) begin
      pre     <= 16'd0;
      us_tick <= 1'b0;
    end else if (pre == US_DIV - 1) begin
      pre     <= 16'd0;
      us_tick <= 1'b1;
    end else begin
      pre     <= pre + 16'd1;
      us_tick <= 1'b0;
    end
  end

  // ---------------------------------------------------------------- operation list
  // op 0..8: initialisation; op 9..42: refresh loop (cmd 0x80, 16 chars, cmd 0xC0, 16 chars)
  localparam integer OP_LOOP = 9;
  localparam integer OP_LAST = 42;

  reg  [5:0] op;
  reg        op_rs, op_nib;
  reg  [7:0] op_byte;
  reg [16:0] op_delay;

  wire [4:0] ch_idx = (op >= 6'd27) ? (op - 6'd27 + 6'd16) : (op - 6'd10);

  always @(*) begin
    op_rs    = 1'b0;
    op_nib   = 1'b0;
    op_byte  = 8'h00;
    op_delay = 17'd60;
    case (op)
      6'd0:  begin op_nib = 1'b1; op_byte = 8'h30; op_delay = 17'd5000; end
      6'd1:  begin op_nib = 1'b1; op_byte = 8'h30; op_delay = 17'd200;  end
      6'd2:  begin op_nib = 1'b1; op_byte = 8'h30; op_delay = 17'd200;  end
      6'd3:  begin op_nib = 1'b1; op_byte = 8'h20; op_delay = 17'd200;  end  // 4-bit mode
      6'd4:  op_byte = 8'h28;                                                 // 2 lines, 5x8
      6'd5:  op_byte = 8'h08;                                                 // display off
      6'd6:  begin op_byte = 8'h01; op_delay = 17'd2000; end                  // clear
      6'd7:  op_byte = 8'h06;                                                 // increment, no shift
      6'd8:  op_byte = 8'h0C;                                                 // display on, no cursor
      6'd9:  op_byte = 8'h80;                                                 // DDRAM line 1
      6'd26: op_byte = 8'hC0;                                                 // DDRAM line 2
      default: begin op_rs = 1'b1; op_byte = text[8*ch_idx +: 8]; end
    endcase
  end

  // ---------------------------------------------------------------- bus sequencer
  localparam [2:0] S_LOAD = 3'd0, S_HI_SET = 3'd1, S_HI_E = 3'd2, S_HI_HOLD = 3'd3,
                   S_LO_E = 3'd4, S_LO_HOLD = 3'd5, S_DELAY = 3'd6;

  reg  [2:0] st;
  reg [16:0] wait_us;
  reg  [7:0] cur_byte;
  reg        cur_nib;
  reg [16:0] cur_delay;

  wire waited = (wait_us == 17'd0);

  always @(posedge clk) begin
    if (rst || reinit) begin
      st      <= S_DELAY;
      wait_us <= POWERUP_US;
      op      <= 6'd0;
      lcd_db  <= 4'h0;
      lcd_e   <= 1'b0;
      lcd_rs  <= 1'b0;
      ready   <= 1'b0;
    end else begin
      if (us_tick && !waited)
        wait_us <= wait_us - 17'd1;
      case (st)
        S_LOAD: begin
          cur_byte  <= op_byte;
          cur_nib   <= op_nib;
          cur_delay <= op_delay;
          lcd_rs    <= op_rs;
          lcd_db    <= op_byte[7:4];
          lcd_e     <= 1'b0;
          wait_us   <= 17'd2;                 // address/data setup before E
          st        <= S_HI_SET;
        end
        S_HI_SET:  if (waited) begin lcd_e <= 1'b1; wait_us <= 17'd2; st <= S_HI_E; end
        S_HI_E:    if (waited) begin lcd_e <= 1'b0; wait_us <= 17'd2; st <= S_HI_HOLD; end
        S_HI_HOLD: if (waited) begin
          if (cur_nib) begin
            wait_us <= cur_delay;
            st      <= S_DELAY;
            op      <= op + 6'd1;               // nibble ops are only in the init list
          end else begin
            lcd_db  <= cur_byte[3:0];
            lcd_e   <= 1'b1;
            wait_us <= 17'd2;
            st      <= S_LO_E;
          end
        end
        S_LO_E:    if (waited) begin lcd_e <= 1'b0; wait_us <= 17'd2; st <= S_LO_HOLD; end
        S_LO_HOLD: if (waited) begin
          wait_us <= cur_delay;
          st      <= S_DELAY;
          op      <= (op == OP_LAST) ? OP_LOOP[5:0] : op + 6'd1;
          if (op == OP_LOOP - 1) ready <= 1'b1;
        end
        S_DELAY: if (waited) begin
          st <= S_LOAD;
        end
        default: st <= S_LOAD;
      endcase
    end
  end

endmodule

`default_nettype wire
