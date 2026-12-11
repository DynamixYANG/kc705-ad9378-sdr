// Tx stream engine: host packets -> DAC sample words (docs/protocol.md section 1).
//
//  pkt_clk (250 MHz)                            | clk (JESD device clock)
//  s_axis -> splitter --header--> async FIFO ---|--> sequencer -> [sc12_unpack] -> out FIFO -> time gate -> m_axis
//                    --payload--> async FIFO ---|        \-> m_load (DDR3 waveform upload)
//
// * Headers and payload travel in separate FIFOs, so the device-clock side moves one payload word
//   per clock with no bubbles between packets of a burst (needed at 1 word/clock, 2 ch sc16).
// * A burst starts with the first packet after idle. If it has HAS_TIME, its first word is handed
//   to the DAC in the cycle where time_now == timestamp (timestamps are multiples of SPC).
//   Later packets of the burst ignore their timestamp. EOB ends the burst.
// * A timed start less than LATE_MARGIN samples ahead is dropped and counted (LATE).
// * m_axis_tvalid is always 1: zeros while idle; zeros + one UNDERFLOW per starvation inside a burst.
// * The splitter checks magic/version/type/length; a frame shorter than its length is zero padded,
//   a longer one truncated, so the two FIFOs never lose step.
`timescale 1ns/1ps
`default_nettype none
module tx_engine #(
  parameter FIFO_WORDS  = 8192,      // payload FIFO, 128-bit words (dp_core: 16384 = 256 KB; credit window for UDP)
  parameter HDR_DEPTH   = 256,      // packet headers in flight (256 KB of 1 KB packets)
  parameter LATE_MARGIN = 64         // samples
) (
  // packet side
  input  wire         pkt_clk,
  input  wire         pkt_rst,
  input  wire [127:0] s_axis_tdata,
  input  wire         s_axis_tvalid,
  output wire         s_axis_tready,
  input  wire         s_axis_tlast,
  output reg  [31:0]  last_seq,          // seq of the last packet accepted into the FIFO
  output reg          seqerr_pulse,
  output reg          badpkt_pulse,
  output wire [31:0]  fifo_level_bytes,
  output wire [31:0]  fifo_size_bytes,
  // device-clock side
  input  wire         clk,
  input  wire         rst,
  input  wire         enable,            // clk domain; low = flush everything
  input  wire         fmt_sc12,
  input  wire         load_mode,
  input  wire [63:0]  time_now,          // advances by SPC = 2 every clock (timekeeper)
  output wire [127:0] m_axis_tdata,      // to util_upack2
  output wire         m_axis_tvalid,
  input  wire         m_axis_tready,
  output wire [127:0] m_load_tdata,      // to burst engine
  output wire         m_load_tvalid,
  input  wire         m_load_tready,
  output wire         m_load_tlast,
  output reg          in_burst,
  output reg          underflow_pulse,
  output reg          late_pulse,
  output reg          eob_pulse,
  output reg          consumed_pulse,    // one packet header consumed (credit interval)
  output wire         word_taken         // a payload word went to the DAC this clock (front-panel rate)
);
  localparam LW = $clog2(FIFO_WORDS);
  assign fifo_size_bytes = FIFO_WORDS * 16;

  // registered (and replicated by synthesis) instead of a combinational OR fanning out to every reset
  (* max_fanout = 128 *) reg dev_rst = 1'b1;
  always @(posedge clk) dev_rst <= rst | !enable;
  // time_now of the next clock, registered: the 64-bit time compares below start from registers
  reg [63:0] t_next = 64'd0;
  always @(posedge clk) t_next <= time_now + 64'd4;
  wire pkt_flush;                       // dev_rst seen in the packet domain
  sync_reset #(.N(4)) u_prst (.clk(pkt_clk), .rst(pkt_rst | dev_rst), .out(pkt_flush));

  // =====================================================================================
  // splitter (pkt_clk)
  // =====================================================================================
  localparam [2:0] S_H0 = 3'd0, S_H1 = 3'd1, S_PAY = 3'd2, S_PAD = 3'd3, S_DRP = 3'd4;
  reg  [2:0]   sstate;
  reg  [31:0]  sh_seq, sh_len, exp_seq;
  reg          sh_sob, sh_eob, sh_time, seq_valid;
  reg  [27:0]  s_left;
  wire         hq_s_ready, pq_s_ready;

  wire [31:0]  w0 = s_axis_tdata[31:0];
  wire [31:0]  w1 = s_axis_tdata[63:32];
  wire         hdr_ok = (w0 == {16'hC705, 16'h0001}) && (w1[3:0] == 4'd1) && (s_axis_tdata[99:96] == 4'd0);

  reg          s_ready;
  always @(*) begin
    case (sstate)
      S_H0, S_DRP: s_ready = 1'b1;
      S_H1:        s_ready = hq_s_ready;
      S_PAY:       s_ready = pq_s_ready;
      default:     s_ready = 1'b0;
    endcase
  end
  assign s_axis_tready = s_ready && !pkt_flush;
  wire s_fire = s_axis_tvalid && s_axis_tready;

  wire         hq_push = (sstate == S_H1) && s_fire;
  wire [135:0] hq_wdata = {5'd0, sh_time, sh_eob, sh_sob, s_axis_tdata[63:0], sh_len, sh_seq};
  wire         pq_push = ((sstate == S_PAY) && s_axis_tvalid && !pkt_flush) || (sstate == S_PAD);
  wire [127:0] pq_wdata = (sstate == S_PAD) ? 128'd0 : s_axis_tdata;

  always @(posedge pkt_clk) begin
    seqerr_pulse <= 1'b0;
    badpkt_pulse <= 1'b0;
    if (pkt_flush) begin
      sstate    <= S_H0;
      seq_valid <= 1'b0;
      last_seq  <= 32'hFFFF_FFFF;
    end else begin
      case (sstate)
        S_H0: if (s_fire) begin
          sh_seq  <= s_axis_tdata[95:64];
          sh_len  <= s_axis_tdata[127:96];
          sh_sob  <= w1[16];
          sh_eob  <= w1[17];
          sh_time <= w1[18];
          if (!hdr_ok) begin
            badpkt_pulse <= 1'b1;
            sstate <= s_axis_tlast ? S_H0 : S_DRP;
          end else if (s_axis_tlast) begin
            badpkt_pulse <= 1'b1;                       // header only half there
          end else begin
            sstate <= S_H1;
            if (seq_valid && s_axis_tdata[95:64] != exp_seq) seqerr_pulse <= 1'b1;
            exp_seq   <= s_axis_tdata[95:64] + 32'd1;
            seq_valid <= 1'b1;
          end
        end
        S_H1: if (s_fire) begin
          last_seq <= sh_seq;
          s_left   <= sh_len[31:4];
          if (sh_len[31:4] == 0) sstate <= s_axis_tlast ? S_H0 : S_DRP;
          else if (s_axis_tlast) begin badpkt_pulse <= 1'b1; sstate <= S_PAD; end
          else sstate <= S_PAY;
        end
        S_PAY: if (s_fire) begin
          s_left <= s_left - 28'd1;
          if (s_left == 28'd1) sstate <= s_axis_tlast ? S_H0 : S_DRP;
          else if (s_axis_tlast) begin badpkt_pulse <= 1'b1; sstate <= S_PAD; end
        end
        S_PAD: if (pq_s_ready) begin
          s_left <= s_left - 28'd1;
          if (s_left == 28'd1) sstate <= S_H0;
        end
        S_DRP: if (s_fire && s_axis_tlast) sstate <= S_H0;
        default: sstate <= S_H0;
      endcase
    end
  end

  // =====================================================================================
  // FIFOs
  // =====================================================================================
  wire [135:0] hq_tdata;
  wire         hq_tvalid;
  reg          hq_pop;
  wire [127:0] pq_tdata;
  wire         pq_tvalid;
  reg          pq_pop;
  wire [LW:0]  pq_depth;

  axis_async_fifo #(.DEPTH(HDR_DEPTH), .DATA_WIDTH(136), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                    .RAM_PIPELINE(1), .FRAME_FIFO(0)) u_hq (
    .s_clk(pkt_clk), .s_rst(pkt_flush), .s_axis_tdata(hq_wdata), .s_axis_tkeep(17'h1FFFF),
    .s_axis_tvalid(hq_push), .s_axis_tready(hq_s_ready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(clk), .m_rst(dev_rst), .m_axis_tdata(hq_tdata), .m_axis_tkeep(), .m_axis_tvalid(hq_tvalid),
    .m_axis_tready(hq_pop), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  axis_async_fifo #(.DEPTH(FIFO_WORDS), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                    .RAM_PIPELINE(2), .FRAME_FIFO(0)) u_pq (
    .s_clk(pkt_clk), .s_rst(pkt_flush), .s_axis_tdata(pq_wdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(pq_push), .s_axis_tready(pq_s_ready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(clk), .m_rst(dev_rst), .m_axis_tdata(pq_tdata), .m_axis_tkeep(), .m_axis_tvalid(pq_tvalid),
    .m_axis_tready(pq_pop), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(pq_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  assign fifo_level_bytes = {{(32-LW-5){1'b0}}, pq_depth, 4'd0};

  // =====================================================================================
  // sequencer (clk)
  // =====================================================================================
  wire [31:0] hh_len  = hq_tdata[63:32];
  wire [63:0] hh_ts   = hq_tdata[127:64];
  wire        hh_sob  = hq_tdata[128];
  wire        hh_eob  = hq_tdata[129];
  wire        hh_time = hq_tdata[130];
  wire [27:0] hh_beats = hh_len[31:4];

  localparam [1:0] D_IDLE = 2'd0, D_PAY = 2'd1, D_DROP = 2'd2;
  reg  [1:0]  dstate;
  reg  [27:0] d_left;
  reg         d_eob;
  reg         d_load;
  reg         burst_open;
  reg         first_word;
  reg         gate_pending;      // a timed first word is on its way to the gate
  reg  [63:0] gate_ts;

  wire        down_ready;        // unpack / out FIFO / load can take a word
  wire        d_fire = (dstate == D_PAY) && pq_tvalid && down_ready;
  wire        d_last = d_fire && (d_left == 28'd1);
  // late check one clock ahead: valid when the header at the FIFO head was already there last clock
  reg         late_r = 1'b0, hh_ok = 1'b0;
  wire        is_late = hh_time && late_r;
  // chain the next header of an open burst on the last beat (no bubble)
  wire        chain = d_last && !d_eob && !d_load && hq_tvalid && (hh_beats != 0) && !load_mode;

  always @(*) begin
    hq_pop = 1'b0;
    if (dstate == D_IDLE && hq_tvalid && hh_ok) begin
      if (load_mode) hq_pop = 1'b1;
      else if (!burst_open && is_late) hq_pop = 1'b1;
      else if (!(!burst_open && hh_time && gate_pending)) hq_pop = 1'b1;
    end
    if (chain) hq_pop = 1'b1;
    pq_pop = d_fire || ((dstate == D_DROP) && pq_tvalid);
  end

  always @(posedge clk) begin
    late_r <= $signed(hh_ts - t_next) < $signed(LATE_MARGIN);
    hh_ok  <= hq_tvalid && !hq_pop && !dev_rst;
  end

  always @(posedge clk) begin
    late_pulse     <= 1'b0;
    consumed_pulse <= 1'b0;
    if (dev_rst) begin
      dstate       <= D_IDLE;
      burst_open   <= 1'b0;
      first_word   <= 1'b0;
      gate_pending <= 1'b0;
    end else begin
      if (gate_taken) gate_pending <= 1'b0;
      if (hq_pop) consumed_pulse <= 1'b1;
      case (dstate)
        D_IDLE: if (hq_pop) begin
          d_left <= hh_beats;
          d_eob  <= hh_eob;
          d_load <= load_mode;
          if (load_mode) begin
            dstate <= (hh_beats == 0) ? D_IDLE : D_PAY;
          end else if (!burst_open && is_late) begin
            late_pulse <= 1'b1;
            dstate <= (hh_beats == 0) ? D_IDLE : D_DROP;
          end else begin
            if (!burst_open) begin
              first_word <= (hh_beats != 0);
              if (hh_time && hh_beats != 0) begin
                gate_pending <= 1'b1;
                gate_ts      <= hh_ts;
              end
            end
            burst_open <= !hh_eob;
            if (hh_beats == 0) begin
              // empty packet: an empty EOB closes the burst; tag nothing (no sample to mark)
              dstate <= D_IDLE;
            end else begin
              burst_open <= 1'b1;
              dstate <= D_PAY;
            end
          end
        end
        D_PAY: if (d_fire) begin
          first_word <= 1'b0;
          d_left <= d_left - 28'd1;
          if (d_left == 28'd1) begin
            if (d_eob) burst_open <= 1'b0;
            if (chain) begin
              d_left <= hh_beats;
              d_eob  <= hh_eob;
            end else begin
              dstate <= D_IDLE;
            end
          end
        end
        D_DROP: if (pq_tvalid) begin
          d_left <= d_left - 28'd1;
          if (d_left == 28'd1) dstate <= D_IDLE;
        end
        default: dstate <= D_IDLE;
      endcase
    end
  end

  // ---------------- load path ----------------
  assign m_load_tdata  = pq_tdata;
  assign m_load_tvalid = (dstate == D_PAY) && d_load && pq_tvalid;
  assign m_load_tlast  = (d_left == 28'd1);

  // ---------------- format conversion ----------------
  wire        o_s_ready;
  wire        sc12_in_ready;
  wire [127:0] unp_tdata;
  wire [1:0]  unp_tuser;
  wire        unp_tvalid;
  wire        smp_valid = (dstate == D_PAY) && !d_load && pq_tvalid;
  wire        smp_last  = (d_left == 28'd1) && d_eob;
  wire        unp_rst = dev_rst || (!burst_open && dstate == D_IDLE && !unp_tvalid);
  sc12_unpack u_unpack (
    .clk(clk), .rst(unp_rst),
    .s_tdata(pq_tdata), .s_tuser({smp_last, first_word}), .s_tvalid(smp_valid && fmt_sc12),
    .s_tready(sc12_in_ready),
    .m_tdata(unp_tdata), .m_tuser(unp_tuser), .m_tvalid(unp_tvalid), .m_tready(o_s_ready && fmt_sc12));

  wire [127:0] cv_tdata  = fmt_sc12 ? unp_tdata : pq_tdata;
  wire         cv_tvalid = fmt_sc12 ? unp_tvalid : smp_valid;
  wire [1:0]   cv_tag    = fmt_sc12 ? unp_tuser : {smp_last, first_word};
  assign down_ready = d_load ? m_load_tready : (fmt_sc12 ? sc12_in_ready : o_s_ready);

  wire [127:0] o_tdata;
  wire         o_tvalid;
  wire [1:0]   o_tag;
  wire         o_tready;
  axis_fifo #(.DEPTH(32), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(1),
              .USER_WIDTH(2), .RAM_PIPELINE(1), .FRAME_FIFO(0)) u_ofifo (
    .clk(clk), .rst(dev_rst),
    .s_axis_tdata(cv_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(cv_tvalid), .s_axis_tready(o_s_ready),
    .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(cv_tag),
    .m_axis_tdata(o_tdata), .m_axis_tkeep(), .m_axis_tvalid(o_tvalid), .m_axis_tready(o_tready),
    .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(o_tag),
    .pause_req(1'b0), .pause_ack(),
    .status_depth(), .status_depth_commit(), .status_overflow(), .status_bad_frame(), .status_good_frame());

  // ---------------- time gate / DAC side ----------------
  // gate_ts_o is loaded one clock before the gate arms, so gate_lt (time_now < gate_ts_o) is a register
  reg  gate_armed, gate_loaded;
  reg  [63:0] gate_ts_o;
  reg  gate_lt = 1'b1;
  always @(posedge clk) gate_lt <= t_next < gate_ts_o;
  wire gated = o_tvalid && o_tag[0] && (gate_armed ? gate_lt : gate_pending);
  wire take  = m_axis_tready && o_tvalid && !gated;
  assign word_taken = take;
  wire gate_taken = take && o_tag[0] && gate_armed;
  assign o_tready      = take;
  assign m_axis_tvalid = 1'b1;
  assign m_axis_tdata  = take ? o_tdata : 128'd0;

  reg starving;
  always @(posedge clk) begin
    underflow_pulse <= 1'b0;
    eob_pulse       <= 1'b0;
    if (dev_rst) begin
      in_burst   <= 1'b0;
      starving   <= 1'b0;
      gate_armed <= 1'b0;
      gate_loaded <= 1'b0;
    end else begin
      if (gate_pending && !gate_loaded && !gate_armed && !gate_taken) begin
        gate_loaded <= 1'b1;
        gate_ts_o   <= gate_ts;
      end
      if (gate_loaded && !gate_armed && !gate_taken) gate_armed <= 1'b1;
      if (gate_taken) begin gate_armed <= 1'b0; gate_loaded <= 1'b0; end
      if (take) begin
        starving <= 1'b0;
        if (o_tag[0]) in_burst <= 1'b1;
        if (o_tag[1]) begin
          in_burst  <= 1'b0;
          eob_pulse <= 1'b1;
        end
      end else if (in_burst && !burst_open && dstate == D_IDLE && !o_tvalid && !unp_tvalid) begin
        in_burst  <= 1'b0;            // burst closed by an empty EOB packet
        eob_pulse <= 1'b1;
      end else if (m_axis_tready && in_burst && !o_tvalid) begin
        if (!starving) underflow_pulse <= 1'b1;
        starving <= 1'b1;
      end
    end
  end
endmodule
`default_nettype wire
