// UDP control port engine (docs/protocol.md section 3), Ethernet logic clock.
// Request payload (64-bit little-endian beats) -> word buffer -> AXI-Lite reads/writes -> response.
// Header words: 0 magic "KCTL", 1 [31:16] seq [7:0] op, 2 address, 3 count, 4 status; data follows.
// Ops: 1 READ, 2 WRITE, 3 DISCOVER, 4 READ_FIFO, 5 WRITE_FIFO. Response sets op bit 7 and status.
`timescale 1ns/1ps
`default_nettype none
module udp_ctrl #(
  parameter MAX_WORDS = 256,
  parameter [31:0] AXI_BASE = 32'h0000_0000      // added to every address (window in the AXI map)
) (
  input  wire        clk,
  input  wire        rst,
  // request in (payload of one UDP datagram) + where it came from
  input  wire        s_hdr_valid,
  output reg         s_hdr_ready,
  input  wire [31:0] s_src_ip,
  input  wire [15:0] s_src_port,
  input  wire        s_broadcast,                 // datagram was sent to a broadcast address
  input  wire [63:0] s_tdata,
  input  wire [7:0]  s_tkeep,
  input  wire        s_tvalid,
  output reg         s_tready,
  input  wire        s_tlast,
  // response out
  output reg         m_hdr_valid,
  input  wire        m_hdr_ready,
  output reg  [31:0] m_dest_ip,
  output reg  [15:0] m_dest_port,
  output reg  [15:0] m_length,                    // UDP payload bytes
  output reg  [63:0] m_tdata,
  output reg  [7:0]  m_tkeep,
  output reg         m_tvalid,
  input  wire        m_tready,
  output reg         m_tlast,
  // AXI-Lite master
  output reg  [31:0] m_axil_awaddr,
  output reg         m_axil_awvalid,
  input  wire        m_axil_awready,
  output reg  [31:0] m_axil_wdata,
  output wire [3:0]  m_axil_wstrb,
  output reg         m_axil_wvalid,
  input  wire        m_axil_wready,
  input  wire [1:0]  m_axil_bresp,
  input  wire        m_axil_bvalid,
  output wire        m_axil_bready,
  output reg  [31:0] m_axil_araddr,
  output reg         m_axil_arvalid,
  input  wire        m_axil_arready,
  input  wire [31:0] m_axil_rdata,
  input  wire [1:0]  m_axil_rresp,
  input  wire        m_axil_rvalid,
  output wire        m_axil_rready,
  output reg         req_pulse
);
  localparam BUFW = MAX_WORDS + 8;
  localparam AB = $clog2(BUFW);
  assign m_axil_wstrb  = 4'hF;
  assign m_axil_bready = 1'b1;
  assign m_axil_rready = 1'b1;

  // Word n of the datagram (header included) lives in (n even ? lo : hi)[n/2]; response data word j
  // is stored as datagram word j+5, so request and response share the layout. One write port each.
  reg [31:0] lo_mem [0:BUFW/2];
  reg [31:0] hi_mem [0:BUFW/2];
  reg [AB:0] n_in;                   // words received
  reg [31:0] r_seqop, r_addr, r_count;
  reg [7:0]  r_op;
  reg [31:0] r_status;
  reg [AB:0] idx;                    // current data word
  reg [AB:0] n_out;                  // data words in the response
  reg        r_bcast;

  localparam [3:0] C_IDLE = 4'd0, C_RX = 4'd1, C_DECODE = 4'd2, C_RD = 4'd3, C_RDW = 4'd4,
                   C_WR = 4'd5, C_WRW = 4'd6, C_HDR = 4'd7, C_TX = 4'd8, C_DROP = 4'd9;
  reg [3:0] st;

  // DISCOVER reads these SYS/XPORT registers
  function [31:0] disc_addr(input [2:0] i);
    case (i)
      3'd0: disc_addr = 32'h04;    // DEVICE_ID
      3'd1: disc_addr = 32'h08;    // FPGA_VERSION
      3'd2: disc_addr = 32'h14;    // PROTO_VERSION
      3'd3: disc_addr = 32'h20;    // DNA_LO
      3'd4: disc_addr = 32'h24;    // DNA_HI
      3'd5: disc_addr = 32'h1C;    // CAPS
      default: disc_addr = 32'h1004; // XPORT.SEL
    endcase
  endfunction

  wire [AB:0] data_words = (r_op == 8'd2 || r_op == 8'd5) ? n_in - 5 : 0;
  // response word stream: 5 header words then n_out data words, two per beat
  reg  [AB:0] tx_w;                   // next word index to send (0..4 header, 5.. data)
  wire [AB:0] tx_total = 5 + n_out;
  function [31:0] resp_word(input [AB:0] w);
    case (w)
      0: resp_word = 32'h4B43544C;
      1: resp_word = {r_seqop[31:16], 8'd0, 1'b1, r_op[6:0]};
      2: resp_word = r_addr;
      3: resp_word = r_count;
      4: resp_word = r_status;
      default: resp_word = w[0] ? hi_mem[w >> 1] : lo_mem[w >> 1];
    endcase
  endfunction
  wire [AB:0] ow = idx + 5;          // datagram index of data word idx

  always @(posedge clk) begin
    req_pulse <= 1'b0;
    if (rst) begin
      st <= C_IDLE; s_hdr_ready <= 0; s_tready <= 0; m_hdr_valid <= 0; m_tvalid <= 0;
      m_axil_awvalid <= 0; m_axil_wvalid <= 0; m_axil_arvalid <= 0;
    end else begin
      case (st)
        C_IDLE: begin
          s_hdr_ready <= 1'b1;
          if (s_hdr_valid && s_hdr_ready) begin
            s_hdr_ready <= 1'b0;
            m_dest_ip   <= s_src_ip;
            m_dest_port <= s_src_port;
            r_bcast     <= s_broadcast;
            n_in        <= 0;
            s_tready    <= 1'b1;
            st          <= C_RX;
          end
        end
        C_RX: if (s_tvalid && s_tready) begin
          // store up to two words per beat; words past the buffer are ignored
          if (n_in < BUFW) begin
            lo_mem[n_in >> 1] <= s_tdata[31:0];
            hi_mem[n_in >> 1] <= s_tdata[63:32];
            case (n_in)
              0: ;                         // magic, checked below
              1: r_seqop <= s_tdata[31:0];
              2: r_addr  <= s_tdata[31:0];
              3: r_count <= s_tdata[31:0];
              default: ;
            endcase
          end
          if (n_in + 1 < BUFW && s_tkeep[4]) begin
            case (n_in + 1)
              1: r_seqop <= s_tdata[63:32];
              2: r_addr  <= s_tdata[63:32];
              3: r_count <= s_tdata[63:32];
              default: ;
            endcase
          end
          if (n_in == 0) r_status <= (s_tdata[31:0] == 32'h4B43544C) ? 32'd0 : 32'hFFFF_FFFF;
          n_in <= n_in + (s_tkeep[4] ? 2 : 1);
          if (s_tlast) begin
            s_tready <= 1'b0;
            st <= C_DECODE;
          end
        end
        C_DECODE: begin
          r_op  <= r_seqop[7:0];
          idx   <= 0;
          n_out <= 0;
          if (r_status != 0 || n_in < 5) begin
            st <= C_IDLE;                                   // not ours: drop silently
          end else begin
            req_pulse <= 1'b1;
            case (r_seqop[7:0])
              8'd1, 8'd4: begin
                if (r_count > MAX_WORDS) begin r_status <= 32'd3; st <= C_HDR; end
                else st <= (r_count == 0) ? C_HDR : C_RD;
              end
              8'd2, 8'd5: begin
                if (r_count > MAX_WORDS || r_count > n_in - 5) begin r_status <= 32'd2; st <= C_HDR; end
                else st <= (r_count == 0) ? C_HDR : C_WR;
              end
              8'd3: begin r_count <= 32'd7; st <= C_RD; end
              default: begin r_status <= 32'd2; st <= C_HDR; end
            endcase
            if (r_bcast && r_seqop[7:0] != 8'd3) st <= C_IDLE;  // only DISCOVER on broadcast
          end
        end
        C_RD: begin
          m_axil_araddr  <= AXI_BASE + ((r_op == 8'd3) ? disc_addr(idx[2:0]) :
                                        (r_op == 8'd4) ? r_addr : r_addr + {idx, 2'b00});
          m_axil_arvalid <= 1'b1;
          st <= C_RDW;
        end
        C_RDW: begin
          if (m_axil_arvalid && m_axil_arready) m_axil_arvalid <= 1'b0;
          if (m_axil_rvalid) begin
            if (ow[0]) hi_mem[ow >> 1] <= m_axil_rdata; else lo_mem[ow >> 1] <= m_axil_rdata;
            if (m_axil_rresp[1]) r_status <= 32'd1;
            idx   <= idx + 1;
            n_out <= idx + 1;
            st    <= (idx + 1 == r_count) ? C_HDR : C_RD;
          end
        end
        C_WR: begin
          m_axil_awaddr  <= AXI_BASE + ((r_op == 8'd5) ? r_addr : r_addr + {idx, 2'b00});
          m_axil_wdata   <= ow[0] ? hi_mem[ow >> 1] : lo_mem[ow >> 1];
          m_axil_awvalid <= 1'b1;
          m_axil_wvalid  <= 1'b1;
          st <= C_WRW;
        end
        C_WRW: begin
          if (m_axil_awvalid && m_axil_awready) m_axil_awvalid <= 1'b0;
          if (m_axil_wvalid && m_axil_wready)   m_axil_wvalid  <= 1'b0;
          if (m_axil_bvalid) begin
            if (m_axil_bresp[1]) r_status <= 32'd1;
            idx <= idx + 1;
            st  <= (idx + 1 == r_count) ? C_HDR : C_WR;
          end
        end
        C_HDR: begin
          m_length    <= (5 + n_out) * 4;
          m_hdr_valid <= 1'b1;
          tx_w        <= 0;
          if (m_hdr_valid && m_hdr_ready) begin
            m_hdr_valid <= 1'b0;
            st <= C_TX;
          end
        end
        C_TX: begin
          if (!m_tvalid || m_tready) begin
            if (tx_w < tx_total) begin
              m_tdata  <= {resp_word(tx_w + 1), resp_word(tx_w)};
              m_tkeep  <= (tx_w + 1 < tx_total) ? 8'hFF : 8'h0F;
              m_tlast  <= (tx_w + 2 >= tx_total);
              m_tvalid <= 1'b1;
              tx_w     <= tx_w + 2;
            end else begin
              m_tvalid <= 1'b0;
              st <= C_IDLE;
            end
          end
        end
        default: st <= C_IDLE;
      endcase
    end
  end
endmodule
`default_nettype wire
