// 10GbE UDP transport (docs/protocol.md "UDP"). verilog-ethernet 10G MAC (XGMII) + IPv4/ARP/UDP stack.
//   control port 49705 -> udp_ctrl (AXI-Lite master into the register map), replies to the sender
//   data port 49706    -> Tx packets to the packet clock domain (m_axis)
//   s_axis (pkt_clk)   -> ORx packets to HOST_IP:HOST_RX_PORT, Tx credits to HOST_IP:HOST_TX_PORT
// XGMII comes from the AMD 10G Ethernet PCS/PMA (10GBASE-R) core, 156.25 MHz, 64-bit, in the BD.
`timescale 1ns/1ps
`default_nettype none
module udp_xport #(
  parameter [15:0] CTRL_PORT = 16'd49705,
  parameter [15:0] DATA_PORT = 16'd49706,
  parameter [31:0] AXI_BASE  = 32'h0000_0000
) (
  input  wire         clk,               // 156.25 MHz XGMII / logic clock
  input  wire         rst,
  input  wire [63:0]  xgmii_rxd,
  input  wire [7:0]   xgmii_rxc,
  output wire [63:0]  xgmii_txd,
  output wire [7:0]   xgmii_txc,
  // configuration (quasi-static, already in clk domain)
  input  wire [47:0]  local_mac,
  input  wire [31:0]  local_ip,
  input  wire [31:0]  netmask,
  input  wire [31:0]  host_ip,
  input  wire [15:0]  host_rx_port,
  input  wire [15:0]  host_tx_port,
  // packet clock side
  input  wire         pkt_clk,
  input  wire         pkt_rst,
  input  wire [127:0] s_axis_tdata,      // FPGA -> host packets
  input  wire         s_axis_tvalid,
  output wire         s_axis_tready,
  input  wire         s_axis_tlast,
  output wire [127:0] m_axis_tdata,      // host -> FPGA packets
  output wire         m_axis_tvalid,
  input  wire         m_axis_tready,
  output wire         m_axis_tlast,
  // AXI-Lite master (clk)
  output wire [31:0]  m_axil_awaddr,
  output wire         m_axil_awvalid,
  input  wire         m_axil_awready,
  output wire [31:0]  m_axil_wdata,
  output wire [3:0]   m_axil_wstrb,
  output wire         m_axil_wvalid,
  input  wire         m_axil_wready,
  input  wire [1:0]   m_axil_bresp,
  input  wire         m_axil_bvalid,
  output wire         m_axil_bready,
  output wire [31:0]  m_axil_araddr,
  output wire         m_axil_arvalid,
  input  wire         m_axil_arready,
  input  wire [31:0]  m_axil_rdata,
  input  wire [1:0]   m_axil_rresp,
  input  wire         m_axil_rvalid,
  output wire         m_axil_rready,
  // status pulses (clk)
  output reg          rx_pkt_pulse,
  output reg          tx_pkt_pulse,
  output reg          drop_pulse
);
  // ------------------------------------------------------------------ MAC
  wire [63:0] mrx_tdata, mtx_tdata;
  wire [7:0]  mrx_tkeep, mtx_tkeep;
  wire        mrx_tvalid, mrx_tready, mrx_tlast, mrx_tuser;
  wire        mtx_tvalid, mtx_tready, mtx_tlast, mtx_tuser;
  eth_mac_10g_fifo #(
    .ENABLE_PADDING(1), .ENABLE_DIC(1), .MIN_FRAME_LENGTH(64),
    .TX_FIFO_DEPTH(16384), .TX_FRAME_FIFO(1), .RX_FIFO_DEPTH(32768), .RX_FRAME_FIFO(1)
  ) u_mac (
    .rx_clk(clk), .rx_rst(rst), .tx_clk(clk), .tx_rst(rst), .logic_clk(clk), .logic_rst(rst),
    .tx_axis_tdata(mtx_tdata), .tx_axis_tkeep(mtx_tkeep), .tx_axis_tvalid(mtx_tvalid),
    .tx_axis_tready(mtx_tready), .tx_axis_tlast(mtx_tlast), .tx_axis_tuser(mtx_tuser),
    .rx_axis_tdata(mrx_tdata), .rx_axis_tkeep(mrx_tkeep), .rx_axis_tvalid(mrx_tvalid),
    .rx_axis_tready(mrx_tready), .rx_axis_tlast(mrx_tlast), .rx_axis_tuser(mrx_tuser),
    .xgmii_rxd(xgmii_rxd), .xgmii_rxc(xgmii_rxc), .xgmii_txd(xgmii_txd), .xgmii_txc(xgmii_txc),
    .tx_fifo_overflow(), .tx_fifo_bad_frame(), .tx_fifo_good_frame(), .rx_error_bad_frame(),
    .rx_error_bad_fcs(), .rx_fifo_overflow(), .rx_fifo_bad_frame(), .rx_fifo_good_frame(),
    .cfg_ifg(8'd12), .cfg_tx_enable(1'b1), .cfg_rx_enable(1'b1));

  // ------------------------------------------------------------------ Ethernet framing
  wire        rx_eth_hdr_valid, rx_eth_hdr_ready, tx_eth_hdr_valid, tx_eth_hdr_ready;
  wire [47:0] rx_eth_dest_mac, rx_eth_src_mac, tx_eth_dest_mac, tx_eth_src_mac;
  wire [15:0] rx_eth_type, tx_eth_type;
  wire [63:0] rx_eth_tdata, tx_eth_tdata;
  wire [7:0]  rx_eth_tkeep, tx_eth_tkeep;
  wire        rx_eth_tvalid, rx_eth_tready, rx_eth_tlast, rx_eth_tuser;
  wire        tx_eth_tvalid, tx_eth_tready, tx_eth_tlast, tx_eth_tuser;

  eth_axis_rx #(.DATA_WIDTH(64)) u_erx (
    .clk(clk), .rst(rst),
    .s_axis_tdata(mrx_tdata), .s_axis_tkeep(mrx_tkeep), .s_axis_tvalid(mrx_tvalid), .s_axis_tready(mrx_tready),
    .s_axis_tlast(mrx_tlast), .s_axis_tuser(mrx_tuser),
    .m_eth_hdr_valid(rx_eth_hdr_valid), .m_eth_hdr_ready(rx_eth_hdr_ready), .m_eth_dest_mac(rx_eth_dest_mac),
    .m_eth_src_mac(rx_eth_src_mac), .m_eth_type(rx_eth_type),
    .m_eth_payload_axis_tdata(rx_eth_tdata), .m_eth_payload_axis_tkeep(rx_eth_tkeep),
    .m_eth_payload_axis_tvalid(rx_eth_tvalid), .m_eth_payload_axis_tready(rx_eth_tready),
    .m_eth_payload_axis_tlast(rx_eth_tlast), .m_eth_payload_axis_tuser(rx_eth_tuser),
    .busy(), .error_header_early_termination());

  eth_axis_tx #(.DATA_WIDTH(64)) u_etx (
    .clk(clk), .rst(rst),
    .s_eth_hdr_valid(tx_eth_hdr_valid), .s_eth_hdr_ready(tx_eth_hdr_ready), .s_eth_dest_mac(tx_eth_dest_mac),
    .s_eth_src_mac(tx_eth_src_mac), .s_eth_type(tx_eth_type),
    .s_eth_payload_axis_tdata(tx_eth_tdata), .s_eth_payload_axis_tkeep(tx_eth_tkeep),
    .s_eth_payload_axis_tvalid(tx_eth_tvalid), .s_eth_payload_axis_tready(tx_eth_tready),
    .s_eth_payload_axis_tlast(tx_eth_tlast), .s_eth_payload_axis_tuser(tx_eth_tuser),
    .m_axis_tdata(mtx_tdata), .m_axis_tkeep(mtx_tkeep), .m_axis_tvalid(mtx_tvalid), .m_axis_tready(mtx_tready),
    .m_axis_tlast(mtx_tlast), .m_axis_tuser(mtx_tuser), .busy());

  // ------------------------------------------------------------------ IP / ARP / UDP
  wire        rx_udp_hdr_valid;
  reg         rx_udp_hdr_ready;
  wire [31:0] rx_udp_ip_source_ip, rx_udp_ip_dest_ip;
  wire [15:0] rx_udp_source_port, rx_udp_dest_port;
  wire [63:0] rx_udp_tdata;
  wire [7:0]  rx_udp_tkeep;
  wire        rx_udp_tvalid, rx_udp_tlast, rx_udp_tuser;
  reg         rx_udp_tready;

  reg         tx_udp_hdr_valid;
  wire        tx_udp_hdr_ready;
  reg  [31:0] tx_udp_dest_ip;
  reg  [15:0] tx_udp_source_port, tx_udp_dest_port, tx_udp_length;
  reg  [63:0] tx_udp_tdata;
  reg  [7:0]  tx_udp_tkeep;
  reg         tx_udp_tvalid, tx_udp_tlast;
  wire        tx_udp_tready;

  udp_complete_64 #(.UDP_CHECKSUM_GEN_ENABLE(0)) u_udp (
    .clk(clk), .rst(rst),
    .s_eth_hdr_valid(rx_eth_hdr_valid), .s_eth_hdr_ready(rx_eth_hdr_ready), .s_eth_dest_mac(rx_eth_dest_mac),
    .s_eth_src_mac(rx_eth_src_mac), .s_eth_type(rx_eth_type),
    .s_eth_payload_axis_tdata(rx_eth_tdata), .s_eth_payload_axis_tkeep(rx_eth_tkeep),
    .s_eth_payload_axis_tvalid(rx_eth_tvalid), .s_eth_payload_axis_tready(rx_eth_tready),
    .s_eth_payload_axis_tlast(rx_eth_tlast), .s_eth_payload_axis_tuser(rx_eth_tuser),
    .m_eth_hdr_valid(tx_eth_hdr_valid), .m_eth_hdr_ready(tx_eth_hdr_ready), .m_eth_dest_mac(tx_eth_dest_mac),
    .m_eth_src_mac(tx_eth_src_mac), .m_eth_type(tx_eth_type),
    .m_eth_payload_axis_tdata(tx_eth_tdata), .m_eth_payload_axis_tkeep(tx_eth_tkeep),
    .m_eth_payload_axis_tvalid(tx_eth_tvalid), .m_eth_payload_axis_tready(tx_eth_tready),
    .m_eth_payload_axis_tlast(tx_eth_tlast), .m_eth_payload_axis_tuser(tx_eth_tuser),
    // raw IP: unused
    .s_ip_hdr_valid(1'b0), .s_ip_hdr_ready(), .s_ip_dscp(6'd0), .s_ip_ecn(2'd0), .s_ip_length(16'd0),
    .s_ip_ttl(8'd0), .s_ip_protocol(8'd0), .s_ip_source_ip(32'd0), .s_ip_dest_ip(32'd0),
    .s_ip_payload_axis_tdata(64'd0), .s_ip_payload_axis_tkeep(8'd0), .s_ip_payload_axis_tvalid(1'b0),
    .s_ip_payload_axis_tready(), .s_ip_payload_axis_tlast(1'b0), .s_ip_payload_axis_tuser(1'b0),
    .m_ip_hdr_valid(), .m_ip_hdr_ready(1'b1), .m_ip_eth_dest_mac(), .m_ip_eth_src_mac(), .m_ip_eth_type(),
    .m_ip_version(), .m_ip_ihl(), .m_ip_dscp(), .m_ip_ecn(), .m_ip_length(), .m_ip_identification(),
    .m_ip_flags(), .m_ip_fragment_offset(), .m_ip_ttl(), .m_ip_protocol(), .m_ip_header_checksum(),
    .m_ip_source_ip(), .m_ip_dest_ip(), .m_ip_payload_axis_tdata(), .m_ip_payload_axis_tkeep(),
    .m_ip_payload_axis_tvalid(), .m_ip_payload_axis_tready(1'b1), .m_ip_payload_axis_tlast(),
    .m_ip_payload_axis_tuser(),
    // UDP tx
    .s_udp_hdr_valid(tx_udp_hdr_valid), .s_udp_hdr_ready(tx_udp_hdr_ready), .s_udp_ip_dscp(6'd0),
    .s_udp_ip_ecn(2'd0), .s_udp_ip_ttl(8'd64), .s_udp_ip_source_ip(local_ip), .s_udp_ip_dest_ip(tx_udp_dest_ip),
    .s_udp_source_port(tx_udp_source_port), .s_udp_dest_port(tx_udp_dest_port), .s_udp_length(tx_udp_length),
    .s_udp_checksum(16'd0),
    .s_udp_payload_axis_tdata(tx_udp_tdata), .s_udp_payload_axis_tkeep(tx_udp_tkeep),
    .s_udp_payload_axis_tvalid(tx_udp_tvalid), .s_udp_payload_axis_tready(tx_udp_tready),
    .s_udp_payload_axis_tlast(tx_udp_tlast), .s_udp_payload_axis_tuser(1'b0),
    // UDP rx
    .m_udp_hdr_valid(rx_udp_hdr_valid), .m_udp_hdr_ready(rx_udp_hdr_ready), .m_udp_eth_dest_mac(),
    .m_udp_eth_src_mac(), .m_udp_eth_type(), .m_udp_ip_version(), .m_udp_ip_ihl(), .m_udp_ip_dscp(),
    .m_udp_ip_ecn(), .m_udp_ip_length(), .m_udp_ip_identification(), .m_udp_ip_flags(),
    .m_udp_ip_fragment_offset(), .m_udp_ip_ttl(), .m_udp_ip_protocol(), .m_udp_ip_header_checksum(),
    .m_udp_ip_source_ip(rx_udp_ip_source_ip), .m_udp_ip_dest_ip(rx_udp_ip_dest_ip),
    .m_udp_source_port(rx_udp_source_port), .m_udp_dest_port(rx_udp_dest_port), .m_udp_length(),
    .m_udp_checksum(),
    .m_udp_payload_axis_tdata(rx_udp_tdata), .m_udp_payload_axis_tkeep(rx_udp_tkeep),
    .m_udp_payload_axis_tvalid(rx_udp_tvalid), .m_udp_payload_axis_tready(rx_udp_tready),
    .m_udp_payload_axis_tlast(rx_udp_tlast), .m_udp_payload_axis_tuser(rx_udp_tuser),
    .ip_rx_busy(), .ip_tx_busy(), .udp_rx_busy(), .udp_tx_busy(),
    .ip_rx_error_header_early_termination(), .ip_rx_error_payload_early_termination(),
    .ip_rx_error_invalid_header(), .ip_rx_error_invalid_checksum(), .ip_tx_error_payload_early_termination(),
    .ip_tx_error_arp_failed(), .udp_rx_error_header_early_termination(),
    .udp_rx_error_payload_early_termination(), .udp_tx_error_payload_early_termination(),
    .local_mac(local_mac), .local_ip(local_ip), .gateway_ip(local_ip), .subnet_mask(netmask),
    .clear_arp_cache(1'b0));   // no router: hosts are on the local subnet (gateway = self keeps ARP on-link)

  // ------------------------------------------------------------------ RX routing
  wire        bcast_ip = (rx_udp_ip_dest_ip == 32'hFFFF_FFFF) || (rx_udp_ip_dest_ip == (local_ip | ~netmask));
  wire        for_me   = (rx_udp_ip_dest_ip == local_ip);
  localparam [1:0] R_IDLE = 2'd0, R_CTRL = 2'd1, R_DATA = 2'd2, R_DROP = 2'd3;
  reg  [1:0]  rstate;

  wire        ctrl_hdr_ready, ctrl_tready;
  wire        data_s_tready;

  always @(*) begin
    rx_udp_hdr_ready = 1'b0;
    case (rstate)
      R_IDLE: rx_udp_hdr_ready = !(rx_udp_dest_port == CTRL_PORT && (for_me || bcast_ip)) || ctrl_hdr_ready;
      default: rx_udp_hdr_ready = 1'b0;
    endcase
    case (rstate)
      R_CTRL:  rx_udp_tready = ctrl_tready;
      R_DATA:  rx_udp_tready = data_s_tready;
      R_DROP:  rx_udp_tready = 1'b1;
      default: rx_udp_tready = 1'b0;
    endcase
  end

  always @(posedge clk) begin
    rx_pkt_pulse <= 1'b0;
    drop_pulse   <= 1'b0;
    if (rst) begin
      rstate <= R_IDLE;
    end else begin
      case (rstate)
        R_IDLE: if (rx_udp_hdr_valid && rx_udp_hdr_ready) begin
          rx_pkt_pulse <= 1'b1;
          if (rx_udp_dest_port == CTRL_PORT && (for_me || bcast_ip)) rstate <= R_CTRL;
          else if (rx_udp_dest_port == DATA_PORT && for_me) rstate <= R_DATA;
          else begin rstate <= R_DROP; drop_pulse <= 1'b1; end
        end
        default: if (rx_udp_tvalid && rx_udp_tready && rx_udp_tlast) rstate <= R_IDLE;
      endcase
    end
  end

  // data in -> packet clock (128-bit)
  axis_async_fifo_adapter #(
    .DEPTH(32768), .S_DATA_WIDTH(64), .M_DATA_WIDTH(128), .ID_ENABLE(0), .DEST_ENABLE(0),
    .USER_ENABLE(1), .USER_WIDTH(1), .FRAME_FIFO(1), .DROP_BAD_FRAME(1), .DROP_WHEN_FULL(0)
  ) u_rxq (
    .s_clk(clk), .s_rst(rst), .s_axis_tdata(rx_udp_tdata), .s_axis_tkeep(rx_udp_tkeep),
    .s_axis_tvalid(rx_udp_tvalid && rstate == R_DATA), .s_axis_tready(data_s_tready), .s_axis_tlast(rx_udp_tlast),
    .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(rx_udp_tuser),
    .m_clk(pkt_clk), .m_rst(pkt_rst), .m_axis_tdata(m_axis_tdata), .m_axis_tkeep(), .m_axis_tvalid(m_axis_tvalid),
    .m_axis_tready(m_axis_tready), .m_axis_tlast(m_axis_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  // control engine
  wire        c_hdr_valid;
  reg         c_hdr_ready;
  wire [31:0] c_dest_ip;
  wire [15:0] c_dest_port, c_length;
  wire [63:0] c_tdata;
  wire [7:0]  c_tkeep;
  wire        c_tvalid, c_tlast;
  reg         c_tready;
  udp_ctrl #(.AXI_BASE(AXI_BASE)) u_ctrl (
    .clk(clk), .rst(rst),
    .s_hdr_valid(rstate == R_IDLE && rx_udp_hdr_valid && rx_udp_dest_port == CTRL_PORT && (for_me || bcast_ip)),
    .s_hdr_ready(ctrl_hdr_ready), .s_src_ip(rx_udp_ip_source_ip), .s_src_port(rx_udp_source_port),
    .s_broadcast(!for_me), .s_tdata(rx_udp_tdata), .s_tkeep(rx_udp_tkeep),
    .s_tvalid(rx_udp_tvalid && rstate == R_CTRL), .s_tready(ctrl_tready), .s_tlast(rx_udp_tlast),
    .m_hdr_valid(c_hdr_valid), .m_hdr_ready(c_hdr_ready), .m_dest_ip(c_dest_ip), .m_dest_port(c_dest_port),
    .m_length(c_length), .m_tdata(c_tdata), .m_tkeep(c_tkeep), .m_tvalid(c_tvalid), .m_tready(c_tready),
    .m_tlast(c_tlast),
    .m_axil_awaddr(m_axil_awaddr), .m_axil_awvalid(m_axil_awvalid), .m_axil_awready(m_axil_awready),
    .m_axil_wdata(m_axil_wdata), .m_axil_wstrb(m_axil_wstrb), .m_axil_wvalid(m_axil_wvalid),
    .m_axil_wready(m_axil_wready), .m_axil_bresp(m_axil_bresp), .m_axil_bvalid(m_axil_bvalid),
    .m_axil_bready(m_axil_bready), .m_axil_araddr(m_axil_araddr), .m_axil_arvalid(m_axil_arvalid),
    .m_axil_arready(m_axil_arready), .m_axil_rdata(m_axil_rdata), .m_axil_rresp(m_axil_rresp),
    .m_axil_rvalid(m_axil_rvalid), .m_axil_rready(m_axil_rready), .req_pulse());

  // ------------------------------------------------------------------ TX: packets from pkt_clk
  // {type, length} of every outgoing packet travels ahead in a small FIFO so the UDP header can be
  // issued before the payload.
  reg         s_first;
  always @(posedge pkt_clk) begin
    if (pkt_rst) s_first <= 1'b1;
    else if (s_axis_tvalid && s_axis_tready) s_first <= s_axis_tlast;
  end
  wire        lq_s_ready;
  wire        dq_s_ready;
  assign s_axis_tready = dq_s_ready && (!s_first || lq_s_ready);
  wire        lq_push = s_axis_tvalid && s_axis_tready && s_first;
  wire [35:0] lq_tdata;
  wire        lq_tvalid;
  reg         lq_pop;
  axis_async_fifo #(.DEPTH(64), .DATA_WIDTH(36), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                    .FRAME_FIFO(0)) u_lq (
    .s_clk(pkt_clk), .s_rst(pkt_rst), .s_axis_tdata({s_axis_tdata[35:32], s_axis_tdata[127:96]}), .s_axis_tkeep(5'h1F),
    .s_axis_tvalid(lq_push), .s_axis_tready(lq_s_ready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(clk), .m_rst(rst), .m_axis_tdata(lq_tdata), .m_axis_tkeep(), .m_axis_tvalid(lq_tvalid),
    .m_axis_tready(lq_pop), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  wire [63:0] dq_tdata;
  wire [7:0]  dq_tkeep;
  wire        dq_tvalid, dq_tlast;
  reg         dq_tready;
  axis_async_fifo_adapter #(
    .DEPTH(32768), .S_DATA_WIDTH(128), .M_DATA_WIDTH(64), .ID_ENABLE(0), .DEST_ENABLE(0),
    .USER_ENABLE(0), .FRAME_FIFO(0)
  ) u_txq (
    .s_clk(pkt_clk), .s_rst(pkt_rst), .s_axis_tdata(s_axis_tdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(s_axis_tvalid && (!s_first || lq_s_ready)), .s_axis_tready(dq_s_ready),
    .s_axis_tlast(s_axis_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(clk), .m_rst(rst), .m_axis_tdata(dq_tdata), .m_axis_tkeep(dq_tkeep), .m_axis_tvalid(dq_tvalid),
    .m_axis_tready(dq_tready), .m_axis_tlast(dq_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  // ------------------------------------------------------------------ TX arbiter
  localparam [1:0] T_IDLE = 2'd0, T_CTRL = 2'd1, T_DATA = 2'd2;
  reg [1:0] tstate;
  always @(*) begin
    c_hdr_ready = 1'b0;
    lq_pop = 1'b0;
    tx_udp_hdr_valid = 1'b0;
    tx_udp_dest_ip = host_ip;
    tx_udp_source_port = DATA_PORT;
    tx_udp_dest_port = (lq_tdata[35:32] == 4'd2) ? host_tx_port : host_rx_port;
    tx_udp_length = lq_tdata[15:0] + 16'd40;           // 8 UDP + 32 packet header + payload
    if (tstate == T_IDLE) begin
      if (c_hdr_valid) begin
        tx_udp_hdr_valid = 1'b1;
        tx_udp_dest_ip = c_dest_ip;
        tx_udp_source_port = CTRL_PORT;
        tx_udp_dest_port = c_dest_port;
        tx_udp_length = c_length + 16'd8;
        c_hdr_ready = tx_udp_hdr_ready;
      end else if (lq_tvalid) begin
        tx_udp_hdr_valid = 1'b1;
        lq_pop = tx_udp_hdr_ready;
      end
    end
    case (tstate)
      T_CTRL: begin
        tx_udp_tdata = c_tdata; tx_udp_tkeep = c_tkeep; tx_udp_tvalid = c_tvalid; tx_udp_tlast = c_tlast;
        c_tready = tx_udp_tready; dq_tready = 1'b0;
      end
      T_DATA: begin
        tx_udp_tdata = dq_tdata; tx_udp_tkeep = dq_tkeep; tx_udp_tvalid = dq_tvalid; tx_udp_tlast = dq_tlast;
        c_tready = 1'b0; dq_tready = tx_udp_tready;
      end
      default: begin
        tx_udp_tdata = 64'd0; tx_udp_tkeep = 8'd0; tx_udp_tvalid = 1'b0; tx_udp_tlast = 1'b0;
        c_tready = 1'b0; dq_tready = 1'b0;
      end
    endcase
  end

  always @(posedge clk) begin
    tx_pkt_pulse <= 1'b0;
    if (rst) begin
      tstate <= T_IDLE;
    end else begin
      case (tstate)
        T_IDLE: begin
          if (c_hdr_valid && tx_udp_hdr_ready) tstate <= T_CTRL;
          else if (lq_tvalid && tx_udp_hdr_ready) tstate <= T_DATA;
        end
        default: if (tx_udp_tvalid && tx_udp_tready && tx_udp_tlast) begin
          tstate <= T_IDLE;
          tx_pkt_pulse <= 1'b1;
        end
      endcase
    end
  end
endmodule
`default_nettype wire
