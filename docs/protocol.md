# KC705 host ↔ FPGA protocol (v1.0)

`SYS.PROTO_VERSION` = `0x00010000`. The host refuses to open an image whose major version differs.
All words are 32-bit little endian. Register addresses: `docs/regmap/regmap.yaml`.

## 1. Data packet header (PCIe and UDP, 32 bytes)

| Word | Bits | Field | Notes |
|---|---|---|---|
| 0 | 31:16 | magic `0xC705` | |
| 0 | 15:0 | version `0x0001` | |
| 1 | 3:0 | type | 0 ORX_DATA, 1 TX_DATA, 2 TX_CREDIT, 3 reserved (async event) |
| 1 | 7:4 | chan_mask | bit n = channel n present in payload |
| 1 | 11:8 | format | 0 sc16, 1 sc12 |
| 1 | 16 | SOB | first packet of a burst (Tx) / of a capture (ORx) |
| 1 | 17 | EOB | last packet of a burst / finite capture |
| 1 | 18 | HAS_TIME | timestamp valid; Tx: send at timestamp, ORx: always set |
| 1 | 19 | DISCONT | ORx: samples were lost before this packet (overflow) |
| 2 | 31:0 | seq | per stream, starts at 0 on stream enable, wraps |
| 3 | 31:0 | length | payload bytes, multiple of 16 |
| 4 | 31:0 | timestamp lo | sample count of the first sample in the payload |
| 5 | 31:0 | timestamp hi | |
| 6 | 31:0 | credit | TX_CREDIT only: free bytes in Tx FIFO; 0 otherwise |
| 7 | 31:0 | reserved | 0 |

Payload starts at byte 32 (128-bit aligned).

### Sample layout

* Channels are interleaved per sample time: `ch0[t], ch1[t], ch0[t+1], ...` (only channels in chan_mask).
* **sc16**: one word per complex sample, I in bits 15:0, Q in bits 31:16, signed, full scale ±32767.
* **sc12**: 4 complex samples in 3 words (96 bits). Sample k (0..3) occupies bits `24k+23 : 24k` of the
  96-bit little-endian group: I at `24k+11 : 24k`, Q at `24k+23 : 24k+12`. Equivalent to sc16 >> 4.
  Payload length must be a multiple of 48 bytes (lcm of 12 and 16).
* The last packet of a Tx burst is zero-padded to the alignment; the host does this.

### PCIe (XDMA)

* Registers: `/dev/xdmaN_user` (AXI-Lite BAR), mmap'd.
* ORx: `/dev/xdmaN_c2h_0`. The FPGA ends each packet with TLAST, but the host treats the reads as a byte
  stream and frames packets by their headers: a packet longer than one C2H descriptor (64 KB) comes back
  split and padded, and data left in the C2H path by an earlier stream comes first (dropped up to the
  first SOB packet). Packet payload size is `ORX.PKT_BYTES`, at most 65504 so a packet fits one descriptor.
* Tx: `/dev/xdmaN_h2c_0`; every `write()` is one packet. Flow control is PCIe back-pressure.
* `c2h_1` / `h2c_1` are reserved (second stream / burst load).

### UDP (10GbE)

* FPGA control port 49705, FPGA data port 49706. Host sets `XPORT.HOST_IP`, `HOST_RX_PORT`, `HOST_TX_PORT`.
* ORx data: FPGA → `HOST_IP:HOST_RX_PORT`, one packet per datagram, payload `XPORT.UDP_PAYLOAD` bytes.
* Tx data: host → FPGA data port, one packet per datagram (≤ 8192 + 32 bytes, needs MTU 9000).
* Tx credits: every `XPORT.CREDIT_INTERVAL` consumed Tx packets the FPGA sends a TX_CREDIT packet
  to `HOST_IP:HOST_TX_PORT` with `seq` = last Tx seq accepted into the FIFO and `credit` = free FIFO bytes.
  The host may have at most `credit - (bytes sent with seq > credit.seq)` bytes in flight. Lost credit
  packets are harmless; the next one resynchronises.

## 2. Stream status

Underflow, late-packet and EOB-ack reporting is via registers on both transports
(`TX.UNDERFLOWS`, `TX.LATE`, `TX.EOB_ACKS`, `ORX.OVERFLOWS`), polled by the driver in `readStreamStatus`.
ORx overflow is also flagged in-band with `DISCONT`.

## 3. UDP control protocol (port 49705)

Request and response share a 5-word header followed by data words.

| Word | Field |
|---|---|
| 0 | magic `0x4B43544C` ("KCTL") |
| 1 | [31:16] seq, [7:0] op; response sets op bit 7 |
| 2 | address |
| 3 | count (words, ≤ 256) |
| 4 | status (response: 0 ok, 1 bad address, 2 bad op, 3 busy) ; request: 0 |

Ops: 1 READ (count words from address, incrementing), 2 WRITE (count data words follow),
3 DISCOVER (sent to broadcast; response data = DEVICE_ID, FPGA_VERSION, PROTO_VERSION, DNA_LO, DNA_HI, CAPS, XPORT.SEL),
4 READ_FIFO (count reads of the same address), 5 WRITE_FIFO.
Responses go to the request's source address and port. The host retries after 100 ms; seq makes retries idempotent for reads.

## 4. RPC to kc705-cfgd (mailbox)

Opcodes and status codes: `docs/regmap/rpc.yaml`.

1. Acquire `MBOX.LOCK` (write a non-zero token when it reads 0, read back to confirm).
2. Write the request into `MBOX.REQ_BUF`: word 0 = `[31:16] seq, [15:0] opcode`, word 1 = number of argument words, then arguments.
3. Write `MBOX.DOORBELL = GO | seq`.
4. Poll `MBOX.RESP_STATUS` until `DONE` and `SEQ == seq` (firmware clears DONE when it picks up a new doorbell).
5. Read `MBOX.RESP_BUF`: word 0 = `[31:16] seq, [15:0] status`, word 1 = number of reply words, then the reply.
6. Release the lock (write 0) when finished with a sequence of calls.

Long operations (INIT, PROFILE_LOAD, CAL_RUN, TRACK_CAL_RUN_WINDOW, JESD_PRBS, JESD_RELINK, XCVR_EYESCAN) reply `JOB_STARTED`
with reply[0] = job id; poll `JOB_STATUS`. The bring-up step is also published in `SYS.RADIO_STATE`
so `kc705ctl status` works even when the firmware is wedged.

Argument types: u32 by default; `u64` = LO word then HI word; `str32` = 8 words, ASCII, NUL padded.
