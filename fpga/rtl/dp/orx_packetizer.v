// ORx stream engine: continuous sample words -> framed packets (docs/protocol.md section 1).
//
// Input : 128-bit words from util_cpack2 (2 complex samples x 2 channels, or 4 x 1 channel),
//         valid-only, no back-pressure, in the JESD device-clock domain (clk).
// Output: AXI-Stream in the packet clock domain (pkt_clk, 250 MHz), 2 header beats + payload,
//         TLAST on the last beat of each packet. The framer runs faster than the device clock so the
//         2 header beats per packet never throttle a 1-word-per-clock sample stream.
//
// Packets are slotted on the input side. At the first word of a slot the engine checks that the
// payload FIFO can take the whole packet; if not, the slot is dropped (seq still advances,
// OVERFLOWS counts it, the next kept packet carries DISCONT). The header is written to a separate
// header FIFO only after the payload is complete, so the output never stalls inside a packet
// waiting for samples.
`timescale 1ns/1ps
`default_nettype none
module orx_packetizer #(
  parameter FIFO_WORDS = 8192,   // payload FIFO depth, 128-bit words (8192 = 128 KB)
  parameter HDR_DEPTH  = 512,    // headers queued: limits buffering with small packets (512 x 4 KB > the payload FIFO)
  parameter WD_CYCLES  = 4096    // stop watchdog: no input for this long while stopping -> flush
) (
  input  wire         clk,
  input  wire         rst,
  input  wire         pkt_clk,
  input  wire         pkt_rst,
  // configuration (ORX block); sampled when the engine starts
  input  wire         enable,
  input  wire         flush,
  input  wire         timed,
  input  wire [63:0]  start_time,
  input  wire [63:0]  num_samps,     // per channel, 0 = continuous
  input  wire [1:0]   chan_mask,
  input  wire         fmt_sc12,
  input  wire [31:0]  pkt_bytes,
  input  wire [1:0]   tpw_log2,      // samples are 2^tpw_log2 ticks apart (ORX.DECIM)
  input  wire [63:0]  time_now,      // time of the word arriving on the next cycle, minus 2 (start gate)
  input  wire [63:0]  s_time,        // timestamp of the first sample in s_data
  // samples
  input  wire [127:0] s_data,
  input  wire         s_valid,
  // packets (pkt_clk)
  output wire [127:0] m_axis_tdata,
  output wire         m_axis_tvalid,
  input  wire         m_axis_tready,
  output wire         m_axis_tlast,
  // status
  output wire         running,
  output reg          done,
  output reg          ovf_pulse,
  output reg  [31:0]  lost_samps,    // free-running: samples per channel in dropped slots
  output wire [31:0]  fifo_level_bytes,
  output wire         has_room       // a whole slot fits: lossless sources (DDR3 readback) wait on this
);
  localparam LW = $clog2(FIFO_WORDS);
  localparam [2:0] S_IDLE = 3'd0, S_CFG = 3'd1, S_WAIT = 3'd2, S_RUN = 3'd3, S_DONE = 3'd4;

  reg  [2:0]  state;
  reg         c_sc12;
  reg  [1:0]  c_mask;
  reg  [5:0]  c_tpw;          // time increment per input word
  reg  [63:0] start_m2 = 64'd0;   // start_time - 2, registered (start_time is static while armed)
  always @(posedge clk) start_m2 <= (start_time < 64'd2) ? 64'd0 : start_time - 64'd2;
  reg  [31:0] c_win;          // input words per packet (multiple of 4 for sc12)
  reg  [63:0] c_total;        // input words for a finite capture, 0 = continuous

  // ---- configuration arithmetic: a free-running 3-stage pipeline (timing at 245.76 MHz) ----
  // The inputs are static registers while the engine is idle; S_IDLE waits CFG_SETTLE clocks with
  // enable high before S_CFG loads the results, so a config written together with enable is seen.
  localparam CFG_SETTLE = 4'd6;
  wire [31:0] win_max  = FIFO_WORDS / 2;
  // stage 1
  reg         p1_sc12 = 1'b0, p1_two = 1'b0, p1_zero = 1'b0, p1_wz = 1'b0;
  reg  [15:0] p1_y = 16'd0;
  reg  [32:0] p1_ydiv3 = 33'd0;
  reg  [63:0] p1_tot = 64'd0;
  // stage 2
  reg         p2_sc12 = 1'b0, p2_zero = 1'b0;
  reg  [31:0] p2_win = 32'd1;
  reg  [63:0] p2_tot = 64'd0;
  // stage 3 (what S_CFG loads)
  reg  [31:0] cfg_win = 32'd1, cfg_need = 32'd9;
  reg         cfg_win1 = 1'b1;
  reg  [63:0] cfg_tot = 64'd0;
  reg  [5:0]  cfg_tpw = 6'd4;
  always @(posedge clk) begin
    p1_sc12  <= fmt_sc12;
    p1_two   <= (chan_mask == 2'b11);
    p1_zero  <= (num_samps == 64'd0);
    p1_y     <= pkt_bytes[19:4];                                  // 16-byte units, packets < 1 MB
    p1_ydiv3 <= ({17'd0, pkt_bytes[19:4]} * 33'h0AAAB) >> 17;     // exact floor(y/3) for 16-bit y
    p1_wz    <= fmt_sc12 ? (pkt_bytes[19:4] < 16'd3) : (pkt_bytes[19:4] == 16'd0);
    p1_tot   <= (chan_mask == 2'b11) ? ((num_samps + 64'd1) >> 1) : ((num_samps + 64'd3) >> 2);

    p2_sc12  <= p1_sc12;
    p2_zero  <= p1_zero;
    if (p1_wz)
      p2_win <= p1_sc12 ? 32'd4 : 32'd1;
    else if (p1_sc12)
      p2_win <= ({p1_ydiv3[29:0], 2'b00} > win_max) ? win_max : {p1_ydiv3[29:0], 2'b00};
    else
      p2_win <= ({16'd0, p1_y} > win_max) ? win_max : {16'd0, p1_y};
    p2_tot   <= p1_sc12 ? ((p1_tot + 64'd3) & ~64'd3) : p1_tot;

    cfg_win  <= p2_win;
    cfg_need <= (p2_sc12 ? (p2_win >> 2) * 32'd3 : p2_win) + 32'd8;
    cfg_win1 <= (p2_win == 32'd1);
    cfg_tot  <= p2_zero ? 64'd0 : p2_tot;
    cfg_tpw  <= ((chan_mask == 2'b11) ? 6'd2 : 6'd4) << tpw_log2;
  end
  reg  [3:0]  settle = 4'd0;

  // ---- slotting state ----
  reg  [31:0] w_in_pkt;       // input words in the open slot
  reg         slot_keep;
  reg  [63:0] slot_ts;
  reg         slot_discont;
  reg  [63:0] ts_next;
  reg         ts_valid;
  reg  [31:0] seq;
  reg         sob_pending;
  reg         discont_pending;
  reg         stop_req;
  reg         any_sent;
  reg  [15:0] wd_cnt;
  reg         wd_flush;

  // FIFOs
  wire [LW:0] pay_depth;
  wire        hdr_full_n;    // s_axis_tready of header FIFO
  wire [LW:0] free_words = FIFO_WORDS - pay_depth;

  // ---- slot decisions for the current input word ----
  // Everything on the path to the clock enables is a register or a short compare of registers
  // (timing at 245.76 MHz): words left / words in the slot are down counters, the room check uses the
  // full window size (precomputed in S_CFG) against a registered free-space count.
  reg  [63:0] left;           // input words still to take in a finite capture (c_total - words taken)
  reg  [31:0] slot_rem;       // words still to take in the open slot
  reg  [31:0] len_next;       // payload bytes of the open slot after this word
  reg  [31:0] c_bpw;          // payload bytes per input word: 16 (sc16) or 12 (sc12)
  reg  [31:0] c_need;         // FIFO words a full slot needs, + 8
  reg         c_win1;         // c_win == 1
  reg         room_r = 1'b0, has_room_r = 1'b0, hdr_ok_r = 1'b0;
  wire [$clog2(HDR_DEPTH):0] hdr_depth;
  always @(posedge clk) begin
    room_r     <= {{(32-LW-1){1'b0}}, free_words} >= c_need;
    has_room_r <= {{(32-LW-1){1'b0}}, free_words} >= win_max + 32'd16;
    // header FIFO has space for several more pushes: a register, so the downstream ready paths
    // (burst readback) do not start at the FIFO's pointer synchronizers. The depth is ~2 clocks
    // stale and at most one header is pushed per clock, so a margin of 8 is safe.
    hdr_ok_r   <= hdr_full_n && (hdr_depth <= HDR_DEPTH - 8);
  end
  wire        at_slot_start = (w_in_pkt == 32'd0);
  wire        left_lt_win   = (left[63:32] == 32'd0) && (left[31:0] < c_win);
  wire [31:0] this_w        = (c_total != 0 && left_lt_win) ? left[31:0] : c_win;
  wire        room          = room_r && hdr_ok_r;
  wire        keep_now      = at_slot_start ? room : slot_keep;
  assign has_room = has_room_r && hdr_ok_r;
  wire        in_take_now   = keep_now;
  wire [31:0] w_next        = w_in_pkt + 32'd1;
  wire        last_total    = (c_total != 0) && (left == 64'd1);
  wire        grp_end       = !c_sc12 || (w_in_pkt[1:0] == 2'd3);
  // a one-word slot closes on its first word: c_win == 1, or the capture's last word (last_total)
  wire        close_now     = (at_slot_start ? c_win1 : (slot_rem == 32'd1)) || last_total || (stop_req && grp_end);
  wire        eob_now       = last_total || (stop_req && grp_end);
  wire        word_ok = (state == S_RUN) && s_valid && !(at_slot_start && (stop_req || !enable));

  // ---- lost-sample count: input words of dropped slots x samples per channel in a word ----
  reg drop_q = 1'b0, drop_2ch = 1'b0;
  initial lost_samps = 32'd0;
  always @(posedge clk) begin
    drop_q   <= word_ok && !keep_now;
    drop_2ch <= (c_mask == 2'b11);
    if (rst) lost_samps <= 32'd0;
    else if (drop_q) lost_samps <= lost_samps + (drop_2ch ? 32'd2 : 32'd4);
  end

  // ---- data pipeline: one stage for both sc16 and sc12 ----
  wire [127:0] pk_data;
  wire        pk_valid;
  sc12_pack u_pack (
    .clk(clk), .rst(state != S_RUN), .s_data(s_data), .s_valid(word_ok && in_take_now && c_sc12),
    .m_data(pk_data), .m_valid(pk_valid));
  reg [127:0] d16;
  reg         v16;
  always @(posedge clk) begin
    d16 <= s_data;
    v16 <= word_ok && in_take_now && !c_sc12;
  end
  wire [127:0] pay_wdata  = c_sc12 ? pk_data : d16;
  wire         pay_wvalid = c_sc12 ? pk_valid : v16;

  // header pipeline (pushed one cycle after the last payload word enters the pipeline)
  reg         hdr_push;
  reg [135:0] hdr_word;
  // {fmt, mask[1:0], discont, eob, sob, ts[63:0], len[31:0], seq[31:0]}  = 1+2+3+64+32+32 = 134

  always @(posedge clk) begin
    ovf_pulse <= 1'b0;
    hdr_push  <= 1'b0;
    wd_flush  <= 1'b0;
    if (rst || flush) begin
      state <= S_IDLE;
      done  <= 1'b0;
      stop_req <= 1'b0;
    end else begin
      case (state)
        S_IDLE: begin
          done <= 1'b0;
          // FIFOs out of reset, and the config pipeline has settled since enable went high
          if (!enable) settle <= 4'd0;
          else if (settle != CFG_SETTLE) settle <= settle + 4'd1;
          if (enable && hdr_ok_r && settle == CFG_SETTLE) begin
            state <= S_CFG;
            settle <= 4'd0;
          end
        end
        S_CFG: begin
          c_sc12  <= fmt_sc12;
          c_mask  <= (chan_mask == 2'b00) ? 2'b01 : chan_mask;
          c_tpw   <= cfg_tpw;
          c_win   <= cfg_win;
          c_total <= cfg_tot;
          left    <= cfg_tot;
          c_bpw   <= fmt_sc12 ? 32'd12 : 32'd16;
          c_need  <= cfg_need;
          c_win1  <= cfg_win1;
          w_in_pkt <= 32'd0;
          ts_valid <= 1'b0;
          seq <= 32'd0;
          sob_pending <= 1'b1;
          discont_pending <= 1'b0;
          stop_req <= 1'b0;
          any_sent <= 1'b0;
          wd_cnt <= 16'd0;
          slot_keep <= 1'b0;
          state <= timed ? S_WAIT : S_RUN;
          if (!enable) state <= S_IDLE;
        end
        S_WAIT: begin
          if (!enable) state <= S_IDLE;
          else if (time_now >= start_m2) state <= S_RUN;  // first word in S_RUN has time >= start_time
        end
        S_RUN: begin
          if (!enable) stop_req <= 1'b1;
          // stop with no open slot: finish right away (zero-length EOB packet if anything was sent)
          if ((stop_req || !enable) && at_slot_start) begin
            if (any_sent) begin
              hdr_push <= 1'b1;
              hdr_word <= {2'd0, c_sc12, c_mask, 1'b0, 1'b1, 1'b0, ts_next, 32'd0, seq};
            end
            state <= S_IDLE;
          end else if (s_valid) begin
            wd_cnt <= 16'd0;
            if (at_slot_start) begin
              slot_rem     <= this_w - 32'd1;
              len_next     <= c_bpw + c_bpw;
              slot_keep    <= room;
              slot_ts      <= ts_valid ? ts_next : s_time;
              slot_discont <= discont_pending;
              if (!room) begin
                ovf_pulse <= 1'b1;
                discont_pending <= 1'b1;
              end
            end
            ts_next  <= (ts_valid ? ts_next : s_time) + {58'd0, c_tpw};
            ts_valid <= 1'b1;
            if (c_total != 0) left <= left - 64'd1;
            if (!at_slot_start) begin
              slot_rem <= slot_rem - 32'd1;
              len_next <= len_next + c_bpw;
            end
            w_in_pkt <= w_next;
            if (close_now) begin
              w_in_pkt <= 32'd0;
              seq <= seq + 32'd1;
              if (!keep_now && eob_now && hdr_full_n) begin
                // the closing slot was dropped: still tell the host the stream ended
                hdr_push <= 1'b1;
                hdr_word <= {2'd0, c_sc12, c_mask, 1'b1, 1'b1, sob_pending, slot_ts, 32'd0, seq};
              end
              if (keep_now) begin
                hdr_push <= 1'b1;
                hdr_word <= {2'd0, c_sc12, c_mask,
                             (at_slot_start ? discont_pending : slot_discont), eob_now, sob_pending,
                             (at_slot_start ? (ts_valid ? ts_next : s_time) : slot_ts),
                             (at_slot_start ? c_bpw : len_next),
                             seq};
                sob_pending <= 1'b0;
                any_sent <= 1'b1;
                discont_pending <= 1'b0;
              end
              if (last_total) begin
                state <= S_DONE;
                done  <= 1'b1;
              end else if (eob_now) begin
                state <= S_IDLE;
              end
            end
          end else if (stop_req) begin
            wd_cnt <= wd_cnt + 16'd1;
            if (wd_cnt == WD_CYCLES[15:0]) begin
              wd_flush <= 1'b1;   // samples stopped mid-packet: drop everything
              state <= S_IDLE;
            end
          end
        end
        S_DONE: begin
          if (!enable) state <= S_IDLE;
        end
        default: state <= S_IDLE;
      endcase
    end
  end
  assign running = (state == S_WAIT) || (state == S_RUN);

  // ---- FIFOs ----
  wire fifo_rst = rst | flush | wd_flush;

  wire [127:0] pay_tdata;
  wire         pay_tvalid;
  wire         pay_tready;
  // framer reset: pkt-side reset or any flush of the FIFOs (async assert, sync release)
  wire framer_rst;
  sync_reset #(.N(4)) u_frst (.clk(pkt_clk), .rst(pkt_rst | fifo_rst), .out(framer_rst));

  axis_async_fifo #(
    .DEPTH(FIFO_WORDS), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0),
    .USER_ENABLE(0), .RAM_PIPELINE(2), .OUTPUT_FIFO_ENABLE(0), .FRAME_FIFO(0)
  ) u_pay (
    .s_clk(clk), .s_rst(fifo_rst),
    .s_axis_tdata(pay_wdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(pay_wvalid), .s_axis_tready(),
    .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(pkt_clk), .m_rst(framer_rst),
    .m_axis_tdata(pay_tdata), .m_axis_tkeep(), .m_axis_tvalid(pay_tvalid), .m_axis_tready(pay_tready),
    .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(pay_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  wire [135:0] hq_tdata;
  wire         hq_tvalid;
  reg          hq_tready;
  axis_async_fifo #(
    .DEPTH(HDR_DEPTH), .DATA_WIDTH(136), .KEEP_ENABLE(0), .LAST_ENABLE(0),
    .USER_ENABLE(0), .RAM_PIPELINE(1), .OUTPUT_FIFO_ENABLE(0), .FRAME_FIFO(0)
  ) u_hdr (
    .s_clk(clk), .s_rst(fifo_rst),
    .s_axis_tdata(hdr_word), .s_axis_tkeep(17'h1FFFF), .s_axis_tvalid(hdr_push), .s_axis_tready(hdr_full_n),
    .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(pkt_clk), .m_rst(framer_rst),
    .m_axis_tdata(hq_tdata), .m_axis_tkeep(), .m_axis_tvalid(hq_tvalid), .m_axis_tready(hq_tready),
    .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(hdr_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  assign fifo_level_bytes = {{(32-LW-5){1'b0}}, pay_depth, 4'd0};

  // ---- output framer ----
  wire [31:0] h_seq  = hq_tdata[31:0];
  wire [31:0] h_len  = hq_tdata[63:32];
  wire [63:0] h_ts   = hq_tdata[127:64];
  wire        h_sob  = hq_tdata[128];
  wire        h_eob  = hq_tdata[129];
  wire        h_disc = hq_tdata[130];
  wire [1:0]  h_mask = hq_tdata[132:131];
  wire        h_fmt  = hq_tdata[133];

  wire [31:0] w0 = {16'hC705, 16'h0001};
  wire [31:0] w1 = {12'd0, h_disc, 1'b1, h_eob, h_sob, 4'd0, 3'd0, h_fmt, 2'b00, h_mask, 4'd0 /*type ORX_DATA*/};

  localparam [1:0] O_H0 = 2'd0, O_H1 = 2'd1, O_PAY = 2'd2;
  reg [1:0]  ostate;
  reg [27:0] beats_left;

  assign m_axis_tdata  = (ostate == O_H0) ? {h_len, h_seq, w1, w0}
                       : (ostate == O_H1) ? {32'd0, 32'd0, h_ts}
                       : pay_tdata;
  assign m_axis_tvalid = (ostate == O_PAY) ? pay_tvalid : hq_tvalid;
  assign m_axis_tlast  = (ostate == O_H1) ? (h_len[31:4] == 0) : (ostate == O_PAY) && (beats_left == 1);
  assign pay_tready    = (ostate == O_PAY) && m_axis_tready;

  always @(*) hq_tready = (ostate == O_H1) && m_axis_tready;

  always @(posedge pkt_clk) begin
    if (framer_rst) begin
      ostate <= O_H0;
    end else begin
      case (ostate)
        O_H0: if (hq_tvalid && m_axis_tready) ostate <= O_H1;
        O_H1: if (hq_tvalid && m_axis_tready) begin
                beats_left <= h_len[31:4];
                ostate <= (h_len[31:4] == 0) ? O_H0 : O_PAY;
              end
        O_PAY: if (pay_tvalid && m_axis_tready) begin
                beats_left <= beats_left - 28'd1;
                if (beats_left == 1) ostate <= O_H0;
              end
        default: ostate <= O_H0;
      endcase
    end
  end
endmodule
`default_nettype wire
