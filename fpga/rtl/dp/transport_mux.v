// Transport selector (pkt_clk). Connects the stream engines to the PCIe or the SFP port.
// XPORT.SEL takes effect only while both stream engines are idle and no packet is mid-flight,
// so a switch never cuts a packet. Packets arriving on the unselected port are dropped (counted).
`timescale 1ns/1ps
`default_nettype none
module transport_mux (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   sel_req,          // 0 none, 1 PCIe, 2 SFP
  input  wire         engines_idle,
  output reg  [1:0]   active,
  output reg          drop_pulse,
  // engine side: host->FPGA (to Tx engine) and FPGA->host (from ORx/credit arbiter)
  output wire [127:0] eng_rx_tdata,
  output wire         eng_rx_tvalid,
  input  wire         eng_rx_tready,
  output wire         eng_rx_tlast,
  input  wire [127:0] eng_tx_tdata,
  input  wire         eng_tx_tvalid,
  output wire         eng_tx_tready,
  input  wire         eng_tx_tlast,
  // PCIe port
  input  wire [127:0] pcie_rx_tdata,
  input  wire         pcie_rx_tvalid,
  output wire         pcie_rx_tready,
  input  wire         pcie_rx_tlast,
  output wire [127:0] pcie_tx_tdata,
  output wire         pcie_tx_tvalid,
  input  wire         pcie_tx_tready,
  output wire         pcie_tx_tlast,
  // SFP port
  input  wire [127:0] sfp_rx_tdata,
  input  wire         sfp_rx_tvalid,
  output wire         sfp_rx_tready,
  input  wire         sfp_rx_tlast,
  output wire [127:0] sfp_tx_tdata,
  output wire         sfp_tx_tvalid,
  input  wire         sfp_tx_tready,
  output wire         sfp_tx_tlast
);
  reg in_rx_pkt, in_tx_pkt;   // a packet is mid-flight on the active port
  wire is_pcie = (active == 2'd1);
  wire is_sfp  = (active == 2'd2);

  assign eng_rx_tdata  = is_sfp ? sfp_rx_tdata : pcie_rx_tdata;
  assign eng_rx_tlast  = is_sfp ? sfp_rx_tlast : pcie_rx_tlast;
  assign eng_rx_tvalid = (is_pcie && pcie_rx_tvalid) || (is_sfp && sfp_rx_tvalid);
  assign pcie_rx_tready = is_pcie ? eng_rx_tready : 1'b1;   // unselected: drain
  assign sfp_rx_tready  = is_sfp  ? eng_rx_tready : 1'b1;

  assign pcie_tx_tdata  = eng_tx_tdata;
  assign sfp_tx_tdata   = eng_tx_tdata;
  assign pcie_tx_tlast  = eng_tx_tlast;
  assign sfp_tx_tlast   = eng_tx_tlast;
  assign pcie_tx_tvalid = is_pcie && eng_tx_tvalid;
  assign sfp_tx_tvalid  = is_sfp && eng_tx_tvalid;
  assign eng_tx_tready  = is_pcie ? pcie_tx_tready : is_sfp ? sfp_tx_tready : 1'b1;  // none: discard

  wire rx_fire = eng_rx_tvalid && eng_rx_tready;
  wire tx_fire = eng_tx_tvalid && eng_tx_tready;
  reg  drop_first_p, drop_first_s;

  always @(posedge clk) begin
    drop_pulse <= 1'b0;
    if (rst) begin
      active <= 2'd0;
      in_rx_pkt <= 1'b0;
      in_tx_pkt <= 1'b0;
      drop_first_p <= 1'b1;
      drop_first_s <= 1'b1;
    end else begin
      if (rx_fire) in_rx_pkt <= !eng_rx_tlast;
      if (tx_fire) in_tx_pkt <= !eng_tx_tlast;
      if (sel_req != active && engines_idle && !in_rx_pkt && !in_tx_pkt && !rx_fire && !tx_fire &&
          !eng_tx_tvalid) begin
        active <= (sel_req == 2'd3) ? 2'd0 : sel_req;
        in_rx_pkt <= 1'b0;
        in_tx_pkt <= 1'b0;
      end
      // count packets dropped on the unselected port (one per frame)
      if (!is_pcie && pcie_rx_tvalid) begin
        if (drop_first_p) drop_pulse <= 1'b1;
        drop_first_p <= pcie_rx_tlast;
      end
      if (!is_sfp && sfp_rx_tvalid) begin
        if (drop_first_s) drop_pulse <= 1'b1;
        drop_first_s <= sfp_rx_tlast;
      end
    end
  end
endmodule
`default_nettype wire
