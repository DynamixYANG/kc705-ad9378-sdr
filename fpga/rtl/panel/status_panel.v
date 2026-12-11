// Front-panel status on the KC705 user LEDs and the 16x2 LCD (pkt_clk). See docs/regmap PANEL.
//
// LEDs (GPIO_LED_0..7):
//   0 PCIe link up            1 Tx JESD in sync (AD9378 SYNC~ high)   2 ORx JESD in sync (FPGA SYNC~ high)
//   3 Tx data to the DAC      4 ORx data from the ADC to the host        (3/4 stretched to >= 50 ms)
//   5 SFP link up             6 an error is latched (2 Hz blink)         7 heartbeat, JESD device clock alive
// LCD, refreshed every second:
//   "TX  dddd.dd MB/s" / "ORX dddd.dd MB/s"  JESD-side data rate of the enabled channels over the last second
// While an error is latched the LCD alternates every second with
//   "ERR TXJ ORJ PCIE" / "UF SEQ LATE OVF " showing only the latched ones.
// Errors latch until PANEL.ERRORS is written or the centre button (GPIO_SW_C) is pressed.
`timescale 1ns/1ps
`default_nettype none
module status_panel #(
  parameter CLK_HZ = 250000000
) (
  input  wire        clk,
  input  wire        rst,
  // asynchronous inputs
  input  wire        tx_sync_a,      // AD9378 deframer SYNC~ (high = in sync)
  input  wire        orx_sync_a,     // FPGA ORx receiver SYNC~
  input  wire        btn_clear_a,    // centre push button, active high
  input  wire        dev_hb_a,       // slow toggle from the device clock domain
  // pkt_clk status
  input  wire        pcie_up,
  input  wire        sfp_up,
  input  wire [31:0] tx_units,       // free-running, 16-byte JESD-side units sent to the DAC
  input  wire [31:0] orx_units,      // free-running, 16-byte JESD-side units taken from the ORx
  input  wire [31:0] tx_underflows,  // free-running counts
  input  wire [31:0] tx_late,
  input  wire        tx_seqerr,      // pulse
  input  wire [31:0] orx_overflows,
  input  wire        err_clear,      // pulse (PANEL.ERRORS write)
  // outputs
  output reg  [7:0]  led = 8'd0,
  output wire [6:0]  lcd,
  output reg  [6:0]  errors = 7'd0,  // {OVF, LATE, SEQ, UF, PCIE, ORJ, TXJ}
  output reg  [31:0] tx_rate = 32'd0,   // bytes in the last second
  output reg  [31:0] orx_rate = 32'd0
);
  localparam integer MS = CLK_HZ / 1000;

  // ---------------------------------------------------------------- synchronisers
  (* ASYNC_REG = "TRUE" *) reg [2:0] s_tx = 0, s_orx = 0, s_btn = 0, s_hb = 0;
  always @(posedge clk) begin
    s_tx <= {s_tx[1:0], tx_sync_a}; s_orx <= {s_orx[1:0], orx_sync_a};
    s_btn <= {s_btn[1:0], btn_clear_a}; s_hb <= {s_hb[1:0], dev_hb_a};
  end
  wire tx_sync = s_tx[2], orx_sync = s_orx[2];

  // ---------------------------------------------------------------- time base: 1 ms and 1 s ticks
  reg [31:0] ms_cnt = 0;
  reg        ms_tick = 1'b0, sec_tick = 1'b0;
  reg [9:0]  ms_in_s = 0;
  reg        sec_phase = 1'b0;          // toggles every second (LCD page)
  always @(posedge clk) begin
    ms_tick <= 1'b0; sec_tick <= 1'b0;
    if (rst) begin ms_cnt <= 0; ms_in_s <= 0; end
    else if (ms_cnt >= MS - 1) begin
      ms_cnt <= 0; ms_tick <= 1'b1;
      if (ms_in_s == 10'd999) begin ms_in_s <= 0; sec_tick <= 1'b1; sec_phase <= ~sec_phase; end
      else ms_in_s <= ms_in_s + 1;
    end else ms_cnt <= ms_cnt + 1;
  end

  // ---------------------------------------------------------------- link state: "up" after 1 ms high
  reg [1:0] up_tx = 0, up_orx = 0, up_pcie = 0;   // {up, high for a whole ms}
  reg       tx_up = 1'b0, orx_up = 1'b0, pcie_ok = 1'b0;
  reg       f_txj, f_orj, f_pcie;
  always @(posedge clk) begin
    f_txj <= 1'b0; f_orj <= 1'b0; f_pcie <= 1'b0;
    if (rst) begin tx_up <= 1'b0; orx_up <= 1'b0; pcie_ok <= 1'b0; up_tx <= 0; up_orx <= 0; up_pcie <= 0; end
    else begin
      // a 1 ms window that stayed high marks the link up; any low sample after that is a loss / resync
      if (!tx_sync) begin if (tx_up) f_txj <= 1'b1; tx_up <= 1'b0; up_tx <= 0; end
      else if (ms_tick) begin up_tx <= {up_tx[0], 1'b1}; if (up_tx[0]) tx_up <= 1'b1; end
      if (!orx_sync) begin if (orx_up) f_orj <= 1'b1; orx_up <= 1'b0; up_orx <= 0; end
      else if (ms_tick) begin up_orx <= {up_orx[0], 1'b1}; if (up_orx[0]) orx_up <= 1'b1; end
      if (!pcie_up) begin if (pcie_ok) f_pcie <= 1'b1; pcie_ok <= 1'b0; up_pcie <= 0; end
      else if (ms_tick) begin up_pcie <= {up_pcie[0], 1'b1}; if (up_pcie[0]) pcie_ok <= 1'b1; end
    end
  end

  // ---------------------------------------------------------------- error latches
  reg [31:0] uf_q = 0, late_q = 0, ovf_q = 0;
  // centre button: debounced (stable 10 ms), acts on the press
  reg [3:0]  btn_ms = 0;
  reg        btn_st = 1'b0, btn_press = 1'b0;
  always @(posedge clk) begin
    btn_press <= 1'b0;
    if (s_btn[2] == btn_st) btn_ms <= 0;
    else if (ms_tick) begin
      if (btn_ms == 4'd10) begin btn_st <= s_btn[2]; btn_ms <= 0; btn_press <= s_btn[2]; end
      else btn_ms <= btn_ms + 1;
    end
  end
  always @(posedge clk) begin
    uf_q <= tx_underflows; late_q <= tx_late; ovf_q <= orx_overflows;
    if (rst || err_clear || btn_press) errors <= 7'd0;
    else errors <= errors | {ovf_q != orx_overflows, late_q != tx_late, tx_seqerr,
                             uf_q != tx_underflows, f_pcie, f_orj, f_txj};
  end

  // ---------------------------------------------------------------- data activity (LEDs 3/4) and rates
  reg [31:0] tx_ms = 0, orx_ms = 0, tx_s = 0, orx_s = 0;
  reg [5:0]  tx_hold = 0, orx_hold = 0;
  always @(posedge clk) begin
    if (ms_tick) begin
      tx_ms <= tx_units; orx_ms <= orx_units;
      tx_hold  <= (tx_units  != tx_ms)  ? 6'd50 : (tx_hold  != 0 ? tx_hold  - 1 : 6'd0);
      orx_hold <= (orx_units != orx_ms) ? 6'd50 : (orx_hold != 0 ? orx_hold - 1 : 6'd0);
    end
    if (sec_tick) begin
      tx_s <= tx_units; orx_s <= orx_units;
      tx_rate  <= {tx_units  - tx_s,  4'd0};
      orx_rate <= {orx_units - orx_s, 4'd0};
    end
  end

  // ---------------------------------------------------------------- LEDs
  always @(posedge clk)
    led <= {s_hb[2], (errors != 0) && ms_in_s[8], sfp_up, orx_hold != 0, tx_hold != 0, orx_up, tx_up, pcie_ok};
  // ms_in_s[8]: 256 ms on / off, about 2 Hz

  // ---------------------------------------------------------------- rates to decimal (double dabble)
  reg [39:0] bcd_tx = 0, bcd_orx = 0;   // 10 digits each, latched for display
  reg [39:0] bcd;
  reg [31:0] bin;
  reg [5:0]  bit_n = 0;
  reg        conv = 1'b0, conv_orx = 1'b0;
  integer k;
  reg [39:0] adj;
  always @(*) begin
    adj = bcd;
    for (k = 0; k < 10; k = k + 1)
      if (adj[4*k +: 4] >= 4'd5) adj[4*k +: 4] = adj[4*k +: 4] + 4'd3;
  end
  reg sec_tick_d = 1'b0;
  always @(posedge clk) begin
    sec_tick_d <= sec_tick;               // tx_rate / orx_rate are new from here
    if (rst) begin conv <= 1'b0; bit_n <= 0; end
    else if (!conv) begin
      if (sec_tick_d) begin conv <= 1'b1; conv_orx <= 1'b0; bit_n <= 0; end
    end else if (bit_n == 6'd0) begin      // load
      bin <= conv_orx ? orx_rate : tx_rate; bcd <= 0; bit_n <= 6'd33;
    end else if (bit_n == 6'd1) begin      // 32 shifts done
      if (conv_orx) begin bcd_orx <= bcd; conv <= 1'b0; end
      else begin bcd_tx <= bcd; conv_orx <= 1'b1; end
      bit_n <= 6'd0;
    end else begin
      {bcd, bin} <= {adj, bin} << 1;
      bit_n <= bit_n - 1;
    end
  end

  // ---------------------------------------------------------------- LCD text
  wire [4:0] idx;
  reg  [7:0] ch, ch_q = 8'h20;
  always @(posedge clk) ch_q <= ch;   // the LCD driver samples it >= 50 us after idx changes
  lcd_hd44780 #(.CLK_HZ(CLK_HZ)) u_lcd (.clk(clk), .rst(rst), .char_idx(idx), .char_in(ch_q), .lcd(lcd));
  wire lcd_e = lcd[6];   // (test benches watch this)

  reg show_err = 1'b0;
  always @(posedge clk) if (sec_tick) show_err <= (errors != 0) && sec_phase;

  // digit d (0 = units of bytes/s) of a line's rate, with leading blanks above MB/s units
  function [7:0] digit;
    input [39:0] b; input integer d;
    reg blank;
    begin
      blank = (d == 9 && b[39:36] == 0) || (d == 8 && b[39:32] == 0) || (d == 7 && b[39:28] == 0);
      digit = blank ? " " : {4'h3, b[4*d +: 4]};
    end
  endfunction
  // "TX  dddd.dd MB/s" positions: 4..7 digits 9..6, 8 '.', 9..10 digits 5..4
  function [7:0] rate_ch;
    input [39:0] b; input [3:0] p;
    begin
      case (p)
        4'd4: rate_ch = digit(b, 9); 4'd5: rate_ch = digit(b, 8); 4'd6: rate_ch = digit(b, 7);
        4'd7: rate_ch = digit(b, 6); 4'd8: rate_ch = "."; 4'd9: rate_ch = digit(b, 5);
        4'd10: rate_ch = digit(b, 4); 4'd12: rate_ch = "M"; 4'd13: rate_ch = "B"; 4'd14: rate_ch = "/";
        4'd15: rate_ch = "s"; default: rate_ch = " ";
      endcase
    end
  endfunction
  localparam [127:0] ERR1 = "ERR TXJ ORJ PCIE";
  localparam [127:0] ERR2 = "UF SEQ LATE OVF ";
  // which error (bit of `errors`) owns each column; 7 = always shown ("ERR "), 8 = blank
  function [3:0] err_owner;
    input line2; input [3:0] p;
    begin
      if (!line2) err_owner = (p < 4) ? 4'd7 : (p < 7) ? 4'd0 : (p == 7) ? 4'd8 : (p < 11) ? 4'd1 : (p == 11) ? 4'd8 : 4'd2;
      else        err_owner = (p < 2) ? 4'd3 : (p == 2) ? 4'd8 : (p < 6) ? 4'd4 : (p == 6) ? 4'd8 :
                              (p < 11) ? 4'd5 : (p == 11) ? 4'd8 : (p < 15) ? 4'd6 : 4'd8;
    end
  endfunction
  wire        line2 = idx[4];
  wire [3:0]  col = idx[3:0];
  wire [3:0]  own = err_owner(line2, col);
  wire [7:0]  err_text = line2 ? ERR2[8*(15-col) +: 8] : ERR1[8*(15-col) +: 8];
  always @(*) begin
    if (show_err)
      ch = (own == 4'd7 || (own < 4'd7 && errors[own[2:0]])) ? err_text : " ";
    else if (!line2)
      ch = (col == 0) ? "T" : (col == 1) ? "X" : rate_ch(bcd_tx, col);
    else
      ch = (col == 0) ? "O" : (col == 1) ? "R" : (col == 2) ? "X" : rate_ch(bcd_orx, col);
  end
endmodule
`default_nettype wire
