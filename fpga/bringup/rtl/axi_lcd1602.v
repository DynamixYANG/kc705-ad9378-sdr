// AXI4-Lite front end for the KC705 16x2 LCD (core: fpga/rtl/common/lcd1602.v).
//
// Register map (byte offsets, 32 bit, see ../docs/regmap_bringup.yaml):
//   0x00 BLOCK_ID  ro  0x4C434431 ("LCD1")
//   0x04 CTRL      rw  write bit0 = 1: re-run the panel initialisation; read bit0 = ready
//   0x10 + 4*k TEXT[k]  rw  k = 0..7, characters 4k..4k+3 (bits 7:0 = character 4k).
//                       Characters 0..15 are line 1, 16..31 are line 2. Byte strobes honoured.
// The panel shows "KC705 bring-up" until firmware writes the text.
`timescale 1ns / 1ps
`default_nettype none

module axi_lcd1602 #(
  parameter integer CLK_HZ = 100000000,
  parameter integer POWERUP_US = 50000
) (
  input  wire        s_axi_aclk,
  input  wire        s_axi_aresetn,
  input  wire [11:0] s_axi_awaddr,
  input  wire        s_axi_awvalid,
  output reg         s_axi_awready,
  input  wire [31:0] s_axi_wdata,
  input  wire [3:0]  s_axi_wstrb,
  input  wire        s_axi_wvalid,
  output reg         s_axi_wready,
  output wire [1:0]  s_axi_bresp,
  output reg         s_axi_bvalid,
  input  wire        s_axi_bready,
  input  wire [11:0] s_axi_araddr,
  input  wire        s_axi_arvalid,
  output reg         s_axi_arready,
  output reg  [31:0] s_axi_rdata,
  output wire [1:0]  s_axi_rresp,
  output reg         s_axi_rvalid,
  input  wire        s_axi_rready,

  output wire [3:0]  lcd_db,
  output wire        lcd_e,
  output wire        lcd_rs,
  output wire        lcd_rw
);

  localparam [31:0] BLOCK_ID = 32'h4C434431;
  // "KC705 bring-up  " + 16 spaces, character 0 in the low byte
  localparam [255:0] TEXT_INIT = 256'h20202020202020202020202020202020202070752D676E69726220353037434B;

  assign s_axi_bresp = 2'b00;
  assign s_axi_rresp = 2'b00;

  reg [255:0] text;
  reg         reinit;
  wire        ready;

  lcd1602 #(.CLK_HZ(CLK_HZ), .POWERUP_US(POWERUP_US)) i_lcd (
    .clk    (s_axi_aclk),
    .rst    (!s_axi_aresetn),
    .reinit (reinit),
    .text   (text),
    .lcd_db (lcd_db),
    .lcd_e  (lcd_e),
    .lcd_rs (lcd_rs),
    .lcd_rw (lcd_rw),
    .ready  (ready)
  );

  // ---------------------------------------------------------------- write
  reg [11:0] wr_addr;
  reg [31:0] wr_data;
  reg [3:0]  wr_strb;
  reg        aw_done, w_done;
  integer    b;

  always @(posedge s_axi_aclk) begin
    if (!s_axi_aresetn) begin
      s_axi_awready <= 1'b0;
      s_axi_wready  <= 1'b0;
      s_axi_bvalid  <= 1'b0;
      aw_done       <= 1'b0;
      w_done        <= 1'b0;
      reinit        <= 1'b0;
      text          <= TEXT_INIT;
    end else begin
      s_axi_awready <= 1'b0;
      s_axi_wready  <= 1'b0;
      reinit        <= 1'b0;
      if (s_axi_awvalid && !aw_done && !s_axi_awready && !s_axi_bvalid) begin
        s_axi_awready <= 1'b1;
        wr_addr       <= s_axi_awaddr;
        aw_done       <= 1'b1;
      end
      if (s_axi_wvalid && !w_done && !s_axi_wready && !s_axi_bvalid) begin
        s_axi_wready <= 1'b1;
        wr_data      <= s_axi_wdata;
        wr_strb      <= s_axi_wstrb;
        w_done       <= 1'b1;
      end
      if (aw_done && w_done && !s_axi_bvalid) begin
        if (wr_addr[7:2] == 6'h01)
          reinit <= wr_data[0];
        else if (wr_addr[7:5] == 3'b000 && wr_addr[4]) begin      // 0x10..0x1C
          for (b = 0; b < 4; b = b + 1)
            if (wr_strb[b]) text[32*wr_addr[3:2] + 8*b +: 8] <= wr_data[8*b +: 8];
        end else if (wr_addr[7:5] == 3'b001) begin                  // 0x20..0x2C
          for (b = 0; b < 4; b = b + 1)
            if (wr_strb[b]) text[32*(4 + wr_addr[3:2]) + 8*b +: 8] <= wr_data[8*b +: 8];
        end
        s_axi_bvalid <= 1'b1;
        aw_done      <= 1'b0;
        w_done       <= 1'b0;
      end
      if (s_axi_bvalid && s_axi_bready)
        s_axi_bvalid <= 1'b0;
    end
  end

  // ---------------------------------------------------------------- read
  wire [2:0] rd_k = {s_axi_araddr[5], s_axi_araddr[3:2]};

  always @(posedge s_axi_aclk) begin
    if (!s_axi_aresetn) begin
      s_axi_arready <= 1'b0;
      s_axi_rvalid  <= 1'b0;
      s_axi_rdata   <= 32'd0;
    end else begin
      s_axi_arready <= 1'b0;
      if (s_axi_arvalid && !s_axi_arready && !s_axi_rvalid) begin
        s_axi_arready <= 1'b1;
        s_axi_rvalid  <= 1'b1;
        if (s_axi_araddr[7:2] == 6'h00)
          s_axi_rdata <= BLOCK_ID;
        else if (s_axi_araddr[7:2] == 6'h01)
          s_axi_rdata <= {31'd0, ready};
        else if (s_axi_araddr[7:6] == 2'b00 && (s_axi_araddr[5] || s_axi_araddr[4]))
          s_axi_rdata <= text[32*rd_k +: 32];
        else
          s_axi_rdata <= 32'd0;
      end
      if (s_axi_rvalid && s_axi_rready)
        s_axi_rvalid <= 1'b0;
    end
  end

endmodule

`default_nettype wire
