// Behavioural model of the KC705 FPGA image + kc705-cfgd firmware, used by the in-process mock transport
// and by the kc705-sim UDP device simulator. It follows docs/regmap/regmap.yaml and docs/protocol.md, so
// host code can be tested end to end without hardware. It is not cycle accurate.
#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "kc705/kc705_packet.h"

extern "C" {
#include "radio_sim.h"
#include "rpc_server.h"
}

namespace kc705 {
namespace sim {

struct ModelOptions {
    bool realtime = false;          // ORx paced by wall clock (x speed); otherwise time advances as data is consumed
    double speed = 1.0;
    bool autoInit = true;           // firmware brings the radio up at "power on", like the real board
    std::string profile = "tx245_orx245";
    double toneRfHz = 2400250000.0; // CW tone seen by ORx when the LO is near it
    double toneDbfs = -20.0;
    double noiseDbfs = -200.0;      // <= -150 disables noise (deterministic output)
    double loopbackDb = -20.0;      // Tx -> ORx RF coupling (attenuator in the loop), before ORx gain
    uint32_t caps = 0;              // 0 = default: PCIe | SFP | DDR3 | SC12 | TDD, 2 Tx, numOrx ORx
    unsigned numOrx = 1;            // ORx streams in the default caps: 1 = AD9378-2; 2 exercises the generic 2-slot engine
    uint32_t ddrBytes = 64u << 20;
    uint32_t txFifoBytes = 256u << 10;
    uint64_t dna = 0x00C705C705C705ull;
};

class DeviceModel {
public:
    explicit DeviceModel(const ModelOptions &opt = {});

    // Host-side register access (AXI-Lite semantics from the register map).
    uint32_t read32(uint32_t addr);
    void write32(uint32_t addr, uint32_t value);

    // ORx engine: produce the next packet. Returns bytes, or 0 if nothing is available within waitUs.
    size_t produceOrx(uint8_t *buf, size_t cap, uint32_t payloadBytes, long waitUs);
    // Tx engine: consume one packet from the host.
    void consumeTx(const uint8_t *pkt, size_t n);
    // UDP flow control: true when a credit packet should be sent; fills hdr.
    bool creditDue(kc705_pkt_hdr_t &hdr);

    // Test hooks
    void injectOverflow(uint64_t lostSamples);
    kc705_radio_sim_t &radio() { return radio_; }
    uint64_t now();
    double sampleRate();
    uint32_t transportSel();
    void lock() { mu_.lock(); }
    void unlock() { mu_.unlock(); }

private:
    struct Seg {
        uint64_t start = 0;
        size_t len = 0;    // samples
        uint64_t stride = 1; // ticks per sample (TX.INTERP; the model holds each sample, no filter)
        uint64_t end() const { return start + len * stride; }
        uint8_t mask = 0;
        std::vector<int16_t> iq[2]; // per channel, interleaved I/Q
        bool eob = false;
    };

    uint32_t readRaw(uint32_t addr);
    void writeRaw(uint32_t addr, uint32_t v);
    uint32_t &reg(uint32_t addr) { return regs_[addr]; }
    void fwPoll();
    void setNow(uint64_t t);
    void advanceTo(uint64_t t);
    void orxStart();
    void burstArm();
    bool txSample(unsigned ch, uint64_t t, int16_t &i, int16_t &q);
    unsigned numOrxStreams() const;
    // out[ch] interleaved; samples at t0 + k * stride (ORX.DECIM: the model takes every stride-th tick, no filter)
    void genSamples(uint8_t mask, uint64_t t0, size_t n, std::vector<int16_t> *out, uint64_t stride = 1);
    uint64_t orxStride() { return uint64_t(1) << (readRaw(KC705_ORX_DECIM) & 3); }
    uint64_t txStride() { return uint64_t(1) << (readRaw(KC705_TX_INTERP) & 3); }
    Seg decodeSeg(const uint8_t *payload, size_t bytes, uint8_t mask, uint8_t fmt);

    static uint32_t fwRd(void *ctx, uint32_t addr);
    static void fwWr(void *ctx, uint32_t addr, uint32_t v);

    ModelOptions opt_;
    std::recursive_mutex mu_;
    std::map<uint32_t, uint32_t> regs_;
    std::map<uint32_t, uint8_t> access_;
    std::vector<uint32_t> mbox_;
    kc705_radio_sim_t radio_;
    kc705_rpc_server_t fw_;

    // time
    uint64_t vnow_ = 0;
    uint64_t rtBase_ = 0;
    std::chrono::steady_clock::time_point rtT0_;
    uint32_t latchNowHi_ = 0, latchPpsHi_ = 0;

    // ORx engine
    bool orxOn_ = false;
    uint64_t orxNext_ = 0, orxRemaining_ = 0;
    bool orxFinite_ = false, orxFirst_ = true, orxDone_ = false;
    uint32_t orxSeq_ = 0;
    uint64_t pendingLost_ = 0;
    uint64_t noiseState_ = 0x9E3779B97F4A7C15ull;

    // Tx engine
    bool txOn_ = false, txInBurst_ = false;
    uint64_t txNext_ = 0;
    std::map<uint64_t, Seg> segs_;
    bool txSeqValid_ = false;
    uint32_t txExpect_ = 0, txSinceCredit_ = 0;

    // burst engine
    bool loading_ = false, readback_ = false, burstDone_ = false, burstArmed_ = false;
    std::vector<uint8_t> ddrTx_, ddrOrx_;
    uint8_t capMask_ = 0, capFmt_ = 0;
    uint64_t capTrig_ = 0;
    uint64_t capStride_ = 1;
    size_t rbPos_ = 0;
};

} // namespace sim
} // namespace kc705
