// DDR3 burst engine (BURST block): Tx playback and ORx capture from one trigger, waveform upload,
// capture readback. Control and sample ports in the JESD device clock (clk); burst_dma runs in the
// MIG ui_clk with the 512-bit AXI4 port. Bases/lengths are multiples of 64 bytes.
//
//  LOAD      : CTRL.LOAD routes the Tx stream (tx_engine load port) into DDR3 from TX_BASE until
//              CTRL.LOAD_DONE; the tail is zero padded to 64 bytes. LOADED_BYTES = bytes received.
//  ARM       : prefetches the Tx region, then at TRIG_TIME (or at once with MODE.IMMEDIATE) starts
//              playback (TX_LEN x TX_REPEAT, 0 = until ABORT) and capture of ORX_LEN bytes in the
//              same clock cycle. Play underrun / capture overrun count in ERR_COUNT.
//  READBACK  : streams ORX_LEN bytes from ORX_BASE to the ORx stream engine (ORX.SRC = 3).
`timescale 1ns/1ps
`default_nettype none
module burst_engine #(
  parameter AW = 30,
  parameter FIFO_BYTES = 32768,
  parameter PREFILL_WORDS = 1024
) (
  input  wire          clk,
  input  wire          rst,
  input  wire [63:0]   time_now,
  // exact DAC time of a play word taken this cycle (time_now is the Tx engine's rounded release time);
  // capture starts at the ORx sample stamped with the first played sample's time
  input  wire [63:0]   play_time,
  // control (clk domain; pulses already synchronized)
  input  wire          arm, abort, load, load_done, readback,
  input  wire [2:0]    mode,              // {immediate, capture, play}
  input  wire [31:0]   tx_base, tx_len, tx_repeat, orx_base, orx_len,
  input  wire [63:0]   trig_time,
  output wire [8:0]    status,            // {calib, 3'b0, loading, error, done, running, armed}
  output reg           err_pulse,
  output reg  [31:0]   loaded_bytes,
  // waveform upload from tx_engine
  output wire          load_mode,
  input  wire [127:0]  s_load_tdata,
  input  wire          s_load_tvalid,
  output wire          s_load_tready,
  // playback to the DAC mux
  output wire          play_active,
  output wire [127:0]  m_play_tdata,
  input  wire          m_play_tready,
  // capture from ORx (valid-only)
  input  wire [127:0]  s_cap_data,
  input  wire          s_cap_valid,
  input  wire [63:0]   s_cap_time,        // timestamp of the first sample in s_cap_data
  output reg  [63:0]   cap_time,          // timestamp of the first captured sample (for readback)
  // readback to the ORx engine
  output wire [127:0]  m_rb_tdata,
  output wire          m_rb_tvalid,
  input  wire          m_rb_room,         // packetizer has room for more words
  output wire          rb_active,
  // MIG
  input  wire          ui_clk,
  input  wire          ui_rst,
  input  wire          calib_done,
  output wire [3:0]    m_axi_awid,   output wire [AW-1:0] m_axi_awaddr, output wire [7:0] m_axi_awlen,
  output wire [2:0]    m_axi_awsize, output wire [1:0] m_axi_awburst, output wire m_axi_awlock,
  output wire [3:0]    m_axi_awcache, output wire [2:0] m_axi_awprot, output wire m_axi_awvalid,
  input  wire          m_axi_awready,
  output wire [511:0]  m_axi_wdata,  output wire [63:0] m_axi_wstrb, output wire m_axi_wlast,
  output wire          m_axi_wvalid, input  wire m_axi_wready,
  input  wire [3:0]    m_axi_bid,    input  wire [1:0] m_axi_bresp, input wire m_axi_bvalid,
  output wire          m_axi_bready,
  output wire [3:0]    m_axi_arid,   output wire [AW-1:0] m_axi_araddr, output wire [7:0] m_axi_arlen,
  output wire [2:0]    m_axi_arsize, output wire [1:0] m_axi_arburst, output wire m_axi_arlock,
  output wire [3:0]    m_axi_arcache, output wire [2:0] m_axi_arprot, output wire m_axi_arvalid,
  input  wire          m_axi_arready,
  input  wire [3:0]    m_axi_rid,    input  wire [511:0] m_axi_rdata, input wire [1:0] m_axi_rresp,
  input  wire          m_axi_rlast,  input  wire m_axi_rvalid, output wire m_axi_rready
);
  localparam FW = $clog2(FIFO_BYTES);
  localparam [2:0] B_IDLE = 3'd0, B_LOAD = 3'd1, B_LOADPAD = 3'd2, B_ARMED = 3'd3, B_RUN = 3'd4,
                   B_DRAIN = 3'd5, B_RB = 3'd6;
  reg  [2:0]  st;
  reg         done_l, err_l;
  reg  [31:0] cap_words, rb_cnt;
  // play / capture progress as down counters with registered non-zero flags (timing: the play ready
  // fans out to the whole read FIFO, so it must not come from a 32-bit compare)
  reg  [31:0] play_left, cap_left;
  reg         play_nz, cap_nz, cap_first;
  // play length = (tx_len / 16) * repeat, pipelined from the static configuration
  // (two registers after the multiply so Vivado can fill the DSP M/P and cascade registers)
  reg  [31:0] pw_a = 32'd0, pw_b = 32'd0, pw_m1 = 32'd0, pw_m2 = 32'd0;
  reg  [31:0] play_words_c = 32'd0, prefill_c = 32'd0, prefill;
  always @(posedge clk) begin
    pw_a         <= tx_len >> 4;
    pw_b         <= (tx_repeat == 0) ? 32'd1 : tx_repeat;
    pw_m1        <= pw_a * pw_b;
    pw_m2        <= pw_m1;
    play_words_c <= pw_m2;
    prefill_c    <= (tx_repeat == 0 || play_words_c > PREFILL_WORDS) ? PREFILL_WORDS : play_words_c;
  end
  reg         play_inf, do_play, do_cap;
  reg  [31:0] wr_expect;
  reg  [1:0]  pad_left;

  // ---------------- commands to the MIG domain ----------------
  // Command pulses leave 3 cycles after the values they refer to, so the quasi-static values have
  // settled in ui_clk before the pulse arrives.
  reg rd_start_d, rd_stop_d, wr_start_d, wr_flush_d;
  reg [11:0] cmd_dly;
  // time_now + 2 (time_now advances by 2 per clock), registered so the trigger compare starts from registers
  reg [63:0] t_next = 64'd0;
  always @(posedge clk) t_next <= time_now + 64'd4;
  always @(posedge clk) cmd_dly <= {cmd_dly[7:0], rd_start_d, rd_stop_d, wr_start_d, wr_flush_d};
  wire rd_start_u, rd_stop_u, wr_start_u, wr_flush_u;
  cdc_pulse u_p0 (.src_clk(clk), .src_pulse(cmd_dly[11]), .dst_clk(ui_clk), .dst_pulse(rd_start_u));
  cdc_pulse u_p1 (.src_clk(clk), .src_pulse(cmd_dly[10]), .dst_clk(ui_clk), .dst_pulse(rd_stop_u));
  cdc_pulse u_p2 (.src_clk(clk), .src_pulse(cmd_dly[9]),  .dst_clk(ui_clk), .dst_pulse(wr_start_u));
  cdc_pulse u_p3 (.src_clk(clk), .src_pulse(cmd_dly[8]),  .dst_clk(ui_clk), .dst_pulse(wr_flush_u));
  reg  [31:0] rd_base_d, rd_len_d, rd_rep_d, wr_base_d;
  wire [31:0] rd_base_u, rd_len_u, rd_rep_u, wr_base_u;
  cdc_bits #(.W(128)) u_cfg (.clk(ui_clk), .d({rd_base_d, rd_len_d, rd_rep_d, wr_base_d}),
                             .q({rd_base_u, rd_len_u, rd_rep_u, wr_base_u}));
  wire [31:0] wr_bytes_u, wr_bytes;
  wire        rd_busy_u, rd_busy_d;
  cdc_bits #(.W(1)) u_rbz (.clk(clk), .d(rd_busy_u), .q(rd_busy_d));
  // ARM / READBACK requests are held until the read side is quiet
  reg arm_q, rb_q;
  wire        calib_d;
  cdc_snapshot #(.W(32)) u_wb (.src_clk(ui_clk), .d(wr_bytes_u), .dst_clk(clk), .q(wr_bytes));
  cdc_bits #(.W(1)) u_cal (.clk(clk), .d(calib_done), .q(calib_d));

  // ---------------- FIFOs ----------------
  // The read FIFO is never reset on its own (resetting one side of an async FIFO can replay stale
  // RAM words). Instead it is drained while idle, and a new read waits until the DMA is quiet.
  wire        rd_fifo_rst = rst;
  wire [127:0] rq_tdata;
  wire        rq_tvalid;
  wire        rq_tready;
  wire [FW:0] rq_depth_dev, rq_depth_u;
  wire [511:0] rd_u_tdata;
  wire        rd_u_tvalid;
  axis_async_fifo_adapter #(
    .DEPTH(FIFO_BYTES), .S_DATA_WIDTH(512), .M_DATA_WIDTH(128), .ID_ENABLE(0), .DEST_ENABLE(0),
    .USER_ENABLE(0), .FRAME_FIFO(0), .RAM_PIPELINE(2)
  ) u_rq (
    .s_clk(ui_clk), .s_rst(ui_rst), .s_axis_tdata(rd_u_tdata), .s_axis_tkeep({64{1'b1}}),
    .s_axis_tvalid(rd_u_tvalid), .s_axis_tready(), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(clk), .m_rst(rd_fifo_rst), .m_axis_tdata(rq_tdata), .m_axis_tkeep(), .m_axis_tvalid(rq_tvalid),
    .m_axis_tready(rq_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(rq_depth_u), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(rq_depth_dev), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  wire [15:0] rd_room_u = (FIFO_BYTES - rq_depth_u) >> 6;

  reg  [127:0] wq_tdata;
  reg          wq_tvalid;
  wire         wq_tready;
  wire [511:0] wr_u_tdata;
  wire         wr_u_tvalid, wr_u_tready;
  wire [FW:0]  wq_depth_u;
  axis_async_fifo_adapter #(
    .DEPTH(FIFO_BYTES), .S_DATA_WIDTH(128), .M_DATA_WIDTH(512), .ID_ENABLE(0), .DEST_ENABLE(0),
    .USER_ENABLE(0), .FRAME_FIFO(0), .RAM_PIPELINE(2)
  ) u_wq (
    .s_clk(clk), .s_rst(rst), .s_axis_tdata(wq_tdata), .s_axis_tkeep({16{1'b1}}),
    .s_axis_tvalid(wq_tvalid), .s_axis_tready(wq_tready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(ui_clk), .m_rst(ui_rst), .m_axis_tdata(wr_u_tdata), .m_axis_tkeep(), .m_axis_tvalid(wr_u_tvalid),
    .m_axis_tready(wr_u_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(wq_depth_u), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  wire [15:0] wr_avail_u = wq_depth_u >> 6;

  burst_dma #(.AW(AW), .DW(512), .IDW(4)) u_dma (
    .clk(ui_clk), .rst(ui_rst),
    .rd_start(rd_start_u), .rd_stop(rd_stop_u), .rd_base(rd_base_u), .rd_len(rd_len_u), .rd_repeat(rd_rep_u),
    .rd_busy(), .rd_active(rd_busy_u), .rd_room(rd_room_u),
    .wr_start(wr_start_u), .wr_flush(wr_flush_u), .wr_base(wr_base_u), .wr_bytes(wr_bytes_u), .wr_idle(),
    .m_axis_tdata(rd_u_tdata), .m_axis_tvalid(rd_u_tvalid),
    .s_axis_tdata(wr_u_tdata), .s_axis_tvalid(wr_u_tvalid), .s_axis_tready(wr_u_tready), .s_axis_avail(wr_avail_u),
    .m_axi_awid(m_axi_awid), .m_axi_awaddr(m_axi_awaddr), .m_axi_awlen(m_axi_awlen), .m_axi_awsize(m_axi_awsize),
    .m_axi_awburst(m_axi_awburst), .m_axi_awlock(m_axi_awlock), .m_axi_awcache(m_axi_awcache),
    .m_axi_awprot(m_axi_awprot), .m_axi_awvalid(m_axi_awvalid), .m_axi_awready(m_axi_awready),
    .m_axi_wdata(m_axi_wdata), .m_axi_wstrb(m_axi_wstrb), .m_axi_wlast(m_axi_wlast), .m_axi_wvalid(m_axi_wvalid),
    .m_axi_wready(m_axi_wready), .m_axi_bid(m_axi_bid), .m_axi_bresp(m_axi_bresp), .m_axi_bvalid(m_axi_bvalid),
    .m_axi_bready(m_axi_bready), .m_axi_arid(m_axi_arid), .m_axi_araddr(m_axi_araddr), .m_axi_arlen(m_axi_arlen),
    .m_axi_arsize(m_axi_arsize), .m_axi_arburst(m_axi_arburst), .m_axi_arlock(m_axi_arlock),
    .m_axi_arcache(m_axi_arcache), .m_axi_arprot(m_axi_arprot), .m_axi_arvalid(m_axi_arvalid),
    .m_axi_arready(m_axi_arready), .m_axi_rid(m_axi_rid), .m_axi_rdata(m_axi_rdata), .m_axi_rresp(m_axi_rresp),
    .m_axi_rlast(m_axi_rlast), .m_axi_rvalid(m_axi_rvalid), .m_axi_rready(m_axi_rready));

  // ---------------- device-clock control ----------------
  assign load_mode     = (st == B_LOAD);
  assign s_load_tready = (st == B_LOAD) && wq_tready;
  assign play_active   = (st == B_RUN) && do_play && (play_inf || play_nz);
  wire   play_take     = play_active && m_play_tready;
  assign rq_tready     = play_take ? 1'b1 : ((st == B_RB) && m_rb_room) || (st == B_IDLE);  // idle: drain
  wire   rd_quiet      = !rd_busy_d && !rq_tvalid && (cmd_dly == 12'd0);
  assign m_play_tdata  = (play_take && rq_tvalid) ? rq_tdata : 128'd0;
  assign rb_active     = (st == B_RB);
  assign m_rb_tdata    = rq_tdata;
  assign m_rb_tvalid   = (st == B_RB) && m_rb_room && rq_tvalid;
  reg         cap_wait;   // play + capture: capture waits for the first play take (it sets cap_t0)
  wire   cap_on        = (st == B_RUN) && do_cap && cap_nz && !cap_wait;
  // ORx words reach the engine later than the time base (which is the DAC time of play data taken
  // now), so capture starts at the first word stamped at or after the RUN start time.
  reg  [63:0] cap_t0;
  wire   cap_take      = cap_on && s_cap_valid && (s_cap_time >= cap_t0);
  wire [31:0] rq_words = rq_depth_dev >> 4;
  // prefetch level reached, registered (timing: the FIFO depth is a long path); the FIFO only fills
  // while ARMED, so a one-clock-old flag only delays the start. armed_dly skips the first clocks of
  // ARMED, while the flag still refers to the previous prefill value.
  reg         pre_ok = 1'b0;
  reg  [2:0]  armed_dly = 3'd0;
  always @(posedge clk)
    pre_ok <= (rq_words >= prefill) || (rq_tvalid && rq_words + 32'd16 >= prefill);

  reg drain_load;                     // B_DRAIN after an upload (reported as LOADING, not RUNNING)
  assign status = {calib_d, 3'd0, (st == B_LOAD || st == B_LOADPAD || (st == B_DRAIN && drain_load)), err_l,
                   done_l, (st == B_RUN || (st == B_DRAIN && !drain_load)), (st == B_ARMED || arm_q)};

  always @(posedge clk) begin
    rd_start_d <= 0; rd_stop_d <= 0; wr_start_d <= 0; wr_flush_d <= 0;
    err_pulse  <= 0;
    wq_tvalid  <= 0;
    if (rst) begin
      st <= B_IDLE; done_l <= 0; err_l <= 0; loaded_bytes <= 0; arm_q <= 0; rb_q <= 0;
    end else begin
      if (arm) begin arm_q <= 1; done_l <= 0; end        // DONE refers to the latest command
      if (readback) begin rb_q <= 1; done_l <= 0; end
      // capture words / load words into the write FIFO (one register stage)
      if (st == B_LOAD && s_load_tvalid && wq_tready) begin
        wq_tdata <= s_load_tdata; wq_tvalid <= 1; loaded_bytes <= loaded_bytes + 16;
      end
      if (cap_take) begin
        if (cap_first) cap_time <= s_cap_time;
        cap_first <= 1'b0;
        cap_left <= cap_left - 32'd1;
        cap_nz   <= (cap_left != 32'd1);
        wq_tdata <= s_cap_data; wq_tvalid <= 1;
        if (!wq_tready) begin err_pulse <= 1; err_l <= 1; end
      end
      if (play_take && cap_wait) begin
        cap_t0   <= play_time;
        cap_wait <= 1'b0;
      end
      if (play_take) begin
        play_left <= play_left - 32'd1;
        play_nz   <= (play_left != 32'd1);
        if (!rq_tvalid) begin err_pulse <= 1; err_l <= 1; end
      end
      if (abort) begin
        arm_q <= 0; rb_q <= 0;
        rd_stop_d <= 1;
        wr_flush_d <= 1;
        st <= B_IDLE;
      end else case (st)
        B_IDLE: begin
          if (load) begin
            st <= B_LOAD; loaded_bytes <= 0; done_l <= 0;
            wr_base_d <= tx_base; wr_start_d <= 1;
          end else if ((arm || arm_q) && rd_quiet) begin
            arm_q <= 0;
            done_l <= 0; err_l <= 0;
            do_play <= mode[0]; do_cap <= mode[1];
            play_inf <= (tx_repeat == 0);
            cap_words <= orx_len >> 4; cap_left <= orx_len >> 4; cap_nz <= ((orx_len >> 4) != 0);
            cap_first <= 1'b1;
            rd_base_d <= tx_base; rd_len_d <= tx_len; rd_rep_d <= tx_repeat;
            wr_base_d <= orx_base;
            if (mode[0]) rd_start_d <= 1;
            if (mode[1]) wr_start_d <= 1;
            prefill <= prefill_c;
            armed_dly <= 3'd7;   // > the play-length pipeline depth
            st <= B_ARMED;
          end else if ((readback || rb_q) && rd_quiet) begin
            rb_q <= 0;
            done_l <= 0;
            rd_base_d <= orx_base; rd_len_d <= orx_len; rd_rep_d <= 32'd1;
            rd_start_d <= 1;
            rb_cnt <= 0; cap_words <= orx_len >> 4;
            st <= B_RB;
          end
        end
        B_LOAD: if (load_done) begin
          pad_left <= 2'd0 - loaded_bytes[5:4];      // zero words to reach 64 bytes
          st <= B_LOADPAD;
        end
        B_LOADPAD: begin
          if (pad_left != 0) begin
            if (wq_tready) begin wq_tdata <= 128'd0; wq_tvalid <= 1; pad_left <= pad_left - 1; end
          end else begin
            wr_flush_d <= 1;
            wr_expect  <= (loaded_bytes + 32'd63) & ~32'd63;
            drain_load <= 1'b1;
            st <= B_DRAIN;
          end
        end
        B_ARMED: begin
          // the pipelined play length settles while the prefetch is on its way (many clocks)
          play_left <= play_words_c; play_nz <= (play_words_c != 0); prefill <= prefill_c;
          // wait for prefetch, then for the trigger time (the first RUN cycle has time_now == trig)
          // (FIFO depth excludes up to 16 words held in its output registers and width adapter)
          if (armed_dly != 3'd0) armed_dly <= armed_dly - 3'd1;
          if (armed_dly == 3'd0 && (!do_play || pre_ok) &&
              (mode[2] || t_next >= trig_time)) begin
            st <= B_RUN;
            cap_t0 <= t_next;
            cap_wait <= do_play;
          end
        end
        B_RUN: begin
          // both finish with this clock's word (or already have)
          if ((!do_play || (!play_inf && !(play_take ? (play_left != 32'd1) : play_nz))) &&
              (!do_cap || !(cap_take ? (cap_left != 32'd1) : cap_nz))) begin
            if (do_cap) begin
              wr_flush_d <= 1;
              wr_expect  <= {cap_words[27:0], 4'd0};
              drain_load <= 1'b0;
              st <= B_DRAIN;
            end else begin
              done_l <= 1;
              st <= B_IDLE;
            end
          end
        end
        B_DRAIN: if (wr_bytes >= wr_expect) begin
          done_l <= 1;
          st <= B_IDLE;
        end
        B_RB: begin
          if (m_rb_tvalid) rb_cnt <= rb_cnt + 1;
          if (rb_cnt + (m_rb_tvalid ? 1 : 0) >= cap_words) begin done_l <= 1; st <= B_IDLE; end
        end
        default: st <= B_IDLE;
      endcase
    end
  end
endmodule
`default_nettype wire
