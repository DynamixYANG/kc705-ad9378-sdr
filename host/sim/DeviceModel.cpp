#define KC705_REGMAP_TABLE
#include "DeviceModel.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

#include "kc705/Convert.hpp"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc.h"

namespace kc705 {
namespace sim {

namespace {
constexpr uint32_t kMboxBase = KC705_MBOX_BASE;
constexpr uint32_t kMboxEnd = KC705_MBOX_BASE + 0x1000;
constexpr double kPi = 3.14159265358979323846;

unsigned popcount(uint8_t m) { return kc705_popcount4(m); }
} // namespace

DeviceModel::DeviceModel(const ModelOptions &opt) : opt_(opt), mbox_(1024, 0)
{
    for (size_t i = 0; i < KC705_REG_TABLE_LEN; i++) {
        regs_[kc705_reg_table[i].addr] = kc705_reg_table[i].reset;
        access_[kc705_reg_table[i].addr] = kc705_reg_table[i].access;
    }
    uint32_t caps = opt_.caps;
    if (!caps)
        caps = KC705_SYS_CAPS_PCIE_MASK | KC705_SYS_CAPS_SFP_MASK | KC705_SYS_CAPS_DDR3_MASK | KC705_SYS_CAPS_SC12_MASK |
               KC705_SYS_CAPS_TDD_MASK | KC705_SYS_CAPS_RESAMP_MASK | (2u << KC705_SYS_CAPS_NUM_TX_SHIFT) | (uint32_t(opt_.numOrx ? opt_.numOrx : 1) << KC705_SYS_CAPS_NUM_ORX_SHIFT);
    reg(KC705_SYS_FPGA_VERSION) = 0x00010000; // 0.1.0
    reg(KC705_SYS_GIT_HASH) = 0x00517000;
    reg(KC705_SYS_BUILD_TIME) = 1796774400;
    reg(KC705_SYS_CAPS) = caps;
    reg(KC705_SYS_DNA_LO) = uint32_t(opt_.dna);
    reg(KC705_SYS_DNA_HI) = uint32_t(opt_.dna >> 32);
    reg(KC705_TX_FIFO_SIZE) = opt_.txFifoBytes;
    reg(KC705_BURST_DDR_SIZE) = opt_.ddrBytes;
    rtT0_ = std::chrono::steady_clock::now();

    kc705_radio_sim_init(&radio_);
    kc705_bus_t bus{&DeviceModel::fwRd, &DeviceModel::fwWr, this};
    kc705_rpc_init(&fw_, bus, &kc705_radio_sim_ops, &radio_);
    if (opt_.autoInit) {
        // power-on bring-up, as kc705-cfgd does from flash
        uint32_t req[2 + 8], resp[64], nresp = 0;
        req[0] = kc705_rpc_hdr(0, KC705_OP_INIT);
        req[1] = 8;
        kc705_rpc_put_str32(req + 2, opt_.profile.c_str());
        kc705_rpc_handle(&fw_, req, 10, resp, &nresp);
        for (int i = 0; i < 64 && fw_.job.state == KC705_JOB_RUNNING; i++) kc705_rpc_poll(&fw_);
    }
}

uint32_t DeviceModel::fwRd(void *ctx, uint32_t addr) { return static_cast<DeviceModel *>(ctx)->readRaw(addr); }
void DeviceModel::fwWr(void *ctx, uint32_t addr, uint32_t v) { static_cast<DeviceModel *>(ctx)->writeRaw(addr, v); }

uint32_t DeviceModel::readRaw(uint32_t addr)
{
    if (addr >= kMboxBase && addr < kMboxEnd) {
        if (addr == KC705_MBOX_BLOCK_ID) return KC705_MBOX_BLOCK_ID_VALUE;
        return mbox_[(addr - kMboxBase) / 4];
    }
    auto it = regs_.find(addr);
    return it == regs_.end() ? 0 : it->second;
}

void DeviceModel::writeRaw(uint32_t addr, uint32_t v)
{
    if (addr >= kMboxBase && addr < kMboxEnd) {
        mbox_[(addr - kMboxBase) / 4] = v;
        return;
    }
    regs_[addr] = v;
}

void DeviceModel::fwPoll()
{
    // service a pending doorbell, or advance a running job by a step
    kc705_rpc_poll(&fw_);
}

double DeviceModel::sampleRate()
{
    double fs = double(readRaw(KC705_SYS_SAMPLE_RATE));
    return fs > 0 ? fs : 1e6;
}

uint64_t DeviceModel::now()
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (!opt_.realtime) return vnow_;
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - rtT0_).count();
    return rtBase_ + uint64_t(el * sampleRate() * opt_.speed);
}

void DeviceModel::setNow(uint64_t t)
{
    vnow_ = t;
    rtBase_ = t;
    rtT0_ = std::chrono::steady_clock::now();
    if (orxOn_ && !orxFinite_) orxNext_ = t;
}

uint32_t DeviceModel::transportSel()
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    return readRaw(KC705_XPORT_SEL) & 3;
}

uint32_t DeviceModel::read32(uint32_t addr)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (addr % 4) return 0xFFFFFFFF;
    if (addr >= kMboxBase && addr < kMboxEnd) {
        if (addr == KC705_MBOX_RESP_STATUS || addr == KC705_MBOX_DOORBELL) fwPoll();
        return readRaw(addr);
    }
    switch (addr) {
    case KC705_TIME_NOW_LO: {
        uint64_t t = now();
        latchNowHi_ = uint32_t(t >> 32);
        return uint32_t(t);
    }
    case KC705_TIME_NOW_HI: return latchNowHi_;
    case KC705_TIME_PPS_LAST_LO: {
        uint64_t fs = uint64_t(sampleRate());
        uint64_t t = now() / fs * fs;
        latchPpsHi_ = uint32_t(t >> 32);
        return uint32_t(t);
    }
    case KC705_TIME_PPS_LAST_HI: return latchPpsHi_;
    case KC705_TIME_PPS_COUNT: return uint32_t(now() / uint64_t(sampleRate()));
    case KC705_XPORT_STATUS: {
        uint32_t sel = readRaw(KC705_XPORT_SEL) & 3;
        return KC705_XPORT_STATUS_PCIE_UP_MASK | KC705_XPORT_STATUS_SFP_UP_MASK |
               ((orxOn_ || txOn_) ? KC705_XPORT_STATUS_BUSY_MASK : 0) | (sel << KC705_XPORT_STATUS_ACTIVE_SHIFT);
    }
    case KC705_TX_STATUS: return (txOn_ ? KC705_TX_STATUS_RUNNING_MASK : 0) | (txInBurst_ ? KC705_TX_STATUS_IN_BURST_MASK : 0);
    case KC705_TX_FIFO_LEVEL: return 0;
    case KC705_TX_EOB_ACKS:
    case KC705_TX_UNDERFLOWS:
    case KC705_TX_LATE:
        if (!opt_.realtime && !orxOn_) advanceTo(vnow_);
        else advanceTo(now());
        return readRaw(addr);
    case KC705_ORX_STATUS: return (orxOn_ ? KC705_ORX_STATUS_RUNNING_MASK : 0) | (orxDone_ ? KC705_ORX_STATUS_DONE_MASK : 0);
    case KC705_BURST_STATUS:
        return KC705_BURST_STATUS_CALIB_MASK | (burstArmed_ ? KC705_BURST_STATUS_ARMED_MASK : 0) |
               (burstDone_ ? KC705_BURST_STATUS_DONE_MASK : 0) | (loading_ ? KC705_BURST_STATUS_LOADING_MASK : 0);
    case KC705_SYS_RADIO_STATE: fwPoll(); return readRaw(addr);
    default: break;
    }
    if (addr >= KC705_ADI_BASE) return 0;
    auto it = access_.find(addr);
    if (it != access_.end() && (it->second == KC705_ACC_WO || it->second == KC705_ACC_W1P)) return 0;
    return readRaw(addr);
}

void DeviceModel::write32(uint32_t addr, uint32_t v)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (addr % 4) return;
    if (addr >= kMboxBase && addr < kMboxEnd) {
        if (addr == KC705_MBOX_BLOCK_ID || (addr >= KC705_MBOX_RESP_BUF && addr < KC705_MBOX_DOORBELL)) return;
        writeRaw(addr, v);
        if (addr == KC705_MBOX_DOORBELL && (v & KC705_MBOX_DOORBELL_GO_MASK)) fwPoll();
        return;
    }
    auto it = access_.find(addr);
    if (it == access_.end()) return; // unmapped / ADI window: ignore
    switch (it->second) {
    case KC705_ACC_RO: return;
    case KC705_ACC_RC: writeRaw(addr, 0); return;
    default: break;
    }

    switch (addr) {
    case KC705_ORX_CHAN_MASK: {
        // as kc705_regs.v: only the ORx slots that exist (SYS.CAPS.NUM_ORX) stick
        const uint32_t n = (readRaw(KC705_SYS_CAPS) & KC705_SYS_CAPS_NUM_ORX_MASK) >> KC705_SYS_CAPS_NUM_ORX_SHIFT;
        writeRaw(addr, v & (n >= 2 ? 3u : 1u));
        return;
    }
    case KC705_TX_INTERP:
    case KC705_ORX_DECIM:
        writeRaw(addr, (readRaw(KC705_SYS_CAPS) & KC705_SYS_CAPS_RESAMP_MASK) ? (v & 3) : 0);
        return;
    case KC705_XPORT_SEL:
        if (orxOn_ || txOn_) return; // takes effect only while stopped
        writeRaw(addr, v & 3);
        return;
    case KC705_TIME_CTRL:
        if (v & (KC705_TIME_CTRL_SET_NOW_MASK | KC705_TIME_CTRL_SET_NEXT_PPS_MASK))
            setNow(uint64_t(readRaw(KC705_TIME_SET_LO)) | (uint64_t(readRaw(KC705_TIME_SET_HI)) << 32));
        return;
    case KC705_TX_CTRL: {
        bool en = v & KC705_TX_CTRL_ENABLE_MASK;
        if (v & KC705_TX_CTRL_FLUSH_MASK || !en) {
            segs_.clear();
            txInBurst_ = false;
        }
        if (en && !txOn_) {
            txSeqValid_ = false;
            txSinceCredit_ = 0;
        }
        txOn_ = en;
        writeRaw(addr, v & KC705_TX_CTRL_ENABLE_MASK);
        return;
    }
    case KC705_ORX_CTRL: {
        bool en = v & KC705_ORX_CTRL_ENABLE_MASK;
        writeRaw(addr, v & (KC705_ORX_CTRL_ENABLE_MASK | KC705_ORX_CTRL_TIMED_MASK));
        if (en && !orxOn_) orxStart();
        if (!en) {
            orxOn_ = false;
            readback_ = readback_ && en;
        }
        return;
    }
    case KC705_BURST_CTRL:
        if (v & KC705_BURST_CTRL_LOAD_MASK) {
            loading_ = true;
            ddrTx_.clear();
        }
        if (v & KC705_BURST_CTRL_LOAD_DONE_MASK) {
            loading_ = false;
            writeRaw(KC705_BURST_LOADED_BYTES, uint32_t(ddrTx_.size()));
        }
        if (v & KC705_BURST_CTRL_ABORT_MASK) {
            burstArmed_ = false;
            readback_ = false;
        }
        if (v & KC705_BURST_CTRL_ARM_MASK) burstArm();
        if (v & KC705_BURST_CTRL_READBACK_MASK) {
            readback_ = true;
            rbPos_ = 0;
        }
        return;
    default: break;
    }
    writeRaw(addr, v);
}

void DeviceModel::orxStart()
{
    orxOn_ = true;
    orxDone_ = false;
    orxFirst_ = true;
    orxSeq_ = 0;
    const uint32_t ctrl = readRaw(KC705_ORX_CTRL);
    const uint64_t start = uint64_t(readRaw(KC705_ORX_START_TIME_LO)) | (uint64_t(readRaw(KC705_ORX_START_TIME_HI)) << 32);
    const uint64_t num = uint64_t(readRaw(KC705_ORX_NUM_SAMPS_LO)) | (uint64_t(readRaw(KC705_ORX_NUM_SAMPS_HI)) << 32);
    orxNext_ = (ctrl & KC705_ORX_CTRL_TIMED_MASK) ? start : now();
    orxFinite_ = num != 0;
    orxRemaining_ = num;
}

void DeviceModel::injectOverflow(uint64_t lost)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    pendingLost_ += lost;
}

bool DeviceModel::txSample(unsigned ch, uint64_t t, int16_t &i, int16_t &q)
{
    auto it = segs_.upper_bound(t);
    if (it == segs_.begin()) return false;
    --it;
    const Seg &s = it->second;
    if (t >= s.end() || !(s.mask & (1u << ch))) return false;
    size_t k = size_t((t - s.start) / s.stride);
    i = s.iq[ch][2 * k];
    q = s.iq[ch][2 * k + 1];
    return true;
}

unsigned DeviceModel::numOrxStreams() const
{
    return (regs_.at(KC705_SYS_CAPS) & KC705_SYS_CAPS_NUM_ORX_MASK) >> KC705_SYS_CAPS_NUM_ORX_SHIFT;
}

void DeviceModel::genSamples(uint8_t mask, uint64_t t0, size_t n, std::vector<int16_t> *out, uint64_t stride)
{
    const double fs = sampleRate();
    const uint32_t src = readRaw(KC705_ORX_SRC) & 3;
    for (unsigned ch = 0; ch < 2; ch++) {
        if (!(mask & (1u << ch))) continue;
        out[ch].assign(2 * n, 0);
        // RF input behind this ORx slot: with one ORx stream (AD9378-2) it is the selected ORx1/ORx2 input,
        // which the model couples to the Tx of the same number
        const unsigned in = numOrxStreams() >= 2 ? ch : (radio_.orx_input & 1u);
        const double gainLin = std::pow(10.0, kc705_radio_sim_orx_gain_mdb(radio_.orx_index[in]) / 20000.0);
        const double txLin = std::pow(10.0, (opt_.loopbackDb - radio_.tx_atten_mdb[in] / 1000.0) / 20.0) * gainLin;
        const double amp = std::pow(10.0, opt_.toneDbfs / 20.0) * 32767.0 * gainLin;
        const double noiseAmp = opt_.noiseDbfs <= -150 ? 0.0 : std::pow(10.0, opt_.noiseDbfs / 20.0) * 32767.0;
        const double off = opt_.toneRfHz - double(radio_.lo_hz[0]);
        const bool toneOn = radio_.linked && std::fabs(off) < fs / 2;
        const double w = 2 * kPi * off / fs;
        for (size_t k = 0; k < n; k++) {
            const uint64_t t = t0 + k * stride;
            double I = 0, Q = 0;
            int16_t ti = 0, tq = 0;
            switch (src) {
            case 1: // ramp
                I = double(int16_t(uint16_t(t)));
                Q = double(int16_t(uint16_t(~t)));
                break;
            case 2: // digital loopback (exact)
                if (txSample(ch, t, ti, tq)) {
                    I = ti;
                    Q = tq;
                }
                break;
            default: // RF model
                if (toneOn) {
                    const double ph = std::fmod(w * double(t), 2 * kPi) + (in ? kPi / 2 : 0);
                    I = amp * std::cos(ph);
                    Q = amp * std::sin(ph);
                }
                if (txSample(in, t, ti, tq)) {
                    I += ti * txLin;
                    Q += tq * txLin;
                }
                if (noiseAmp > 0) {
                    for (double *x : {&I, &Q}) {
                        noiseState_ ^= noiseState_ << 13;
                        noiseState_ ^= noiseState_ >> 7;
                        noiseState_ ^= noiseState_ << 17;
                        *x += noiseAmp * ((double(noiseState_ >> 11) / double(1ull << 53)) * 2 - 1) * 1.732;
                    }
                }
                break;
            }
            out[ch][2 * k] = int16_t(std::max(-32768.0, std::min(32767.0, std::round(I))));
            out[ch][2 * k + 1] = int16_t(std::max(-32768.0, std::min(32767.0, std::round(Q))));
        }
    }
}

// Retire Tx segments that have been played by time t: EOB acks and underflows.
void DeviceModel::advanceTo(uint64_t t)
{
    if (!opt_.realtime && t > vnow_) vnow_ = t;
    while (!segs_.empty()) {
        auto it = segs_.begin();
        const Seg &s = it->second;
        const uint64_t end = s.end();
        if (end > t) break;
        if (s.eob) {
            reg(KC705_TX_EOB_ACKS)++;
        } else {
            auto nx = std::next(it);
            if (nx == segs_.end() || nx->first > end) {
                // burst ran dry
                if (nx == segs_.end() && txInBurst_ && txNext_ == end) reg(KC705_TX_UNDERFLOWS)++;
                else if (nx != segs_.end()) reg(KC705_TX_UNDERFLOWS)++;
            }
        }
        segs_.erase(it);
    }
}

DeviceModel::Seg DeviceModel::decodeSeg(const uint8_t *payload, size_t bytes, uint8_t mask, uint8_t fmt)
{
    Seg s;
    s.mask = mask;
    const size_t nCh = popcount(mask);
    if (!nCh) return s;
    s.len = wireTimes(fmt, nCh, bytes);
    s.stride = txStride();
    std::vector<int16_t> tmp[2];
    void *outs[2] = {nullptr, nullptr};
    size_t w = 0;
    for (unsigned ch = 0; ch < 2; ch++) {
        if (!(mask & (1u << ch))) continue;
        s.iq[ch].resize(2 * s.len);
        outs[w++] = s.iq[ch].data();
    }
    unpack(payload, fmt, nCh, 0, s.len, HostFormat::CS16, outs, 0);
    return s;
}

void DeviceModel::consumeTx(const uint8_t *pkt, size_t n)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    kc705_pkt_hdr_t h;
    if (kc705_pkt_decode(pkt, uint32_t(n), &h) != 0 || h.type != KC705_PKT_TYPE_TX_DATA) {
        reg(KC705_XPORT_DROPS)++;
        return;
    }
    if (txSeqValid_ && h.seq != txExpect_) reg(KC705_TX_SEQ_ERRS)++;
    txExpect_ = h.seq + 1;
    txSeqValid_ = true;
    reg(KC705_TX_LAST_SEQ) = h.seq;
    txSinceCredit_++;
    const uint8_t *payload = pkt + KC705_PKT_HDR_BYTES;

    if (loading_) {
        if (ddrTx_.size() + h.length <= opt_.ddrBytes / 2) ddrTx_.insert(ddrTx_.end(), payload, payload + h.length);
        return;
    }
    if (!txOn_) return;

    const uint64_t cur = opt_.realtime ? now() : vnow_;
    if (opt_.realtime) advanceTo(cur);
    Seg s = decodeSeg(payload, h.length, h.chan_mask, h.format);
    s.eob = (h.flags & KC705_PKT_FLAG_EOB) != 0;
    uint64_t start;
    if (h.flags & KC705_PKT_FLAG_HAS_TIME) start = h.timestamp;
    else start = (txInBurst_ && txNext_ >= cur) ? txNext_ : cur;
    if ((h.flags & KC705_PKT_FLAG_HAS_TIME) && start < cur) {
        reg(KC705_TX_LATE)++;
        txInBurst_ = !s.eob;
        return;
    }
    const bool eob = s.eob;
    s.start = start;
    txNext_ = s.end();
    txInBurst_ = !eob;
    segs_[start] = std::move(s);
    // With no ORx running in fast mode nothing else moves time: play a finished burst out immediately.
    // Un-terminated bursts stay queued until more data or EOB arrives.
    if (!opt_.realtime && !orxOn_ && eob) advanceTo(txNext_);
}

bool DeviceModel::creditDue(kc705_pkt_hdr_t &h)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    uint32_t interval = std::max<uint32_t>(1, readRaw(KC705_XPORT_CREDIT_INTERVAL));
    if (txSinceCredit_ < interval) return false;
    txSinceCredit_ = 0;
    std::memset(&h, 0, sizeof(h));
    h.type = KC705_PKT_TYPE_TX_CREDIT;
    h.seq = readRaw(KC705_TX_LAST_SEQ);
    h.credit = opt_.txFifoBytes; // the model drains instantly
    return true;
}

void DeviceModel::burstArm()
{
    const uint32_t mode = readRaw(KC705_BURST_MODE);
    const uint64_t trigReg = uint64_t(readRaw(KC705_BURST_TRIG_TIME_LO)) | (uint64_t(readRaw(KC705_BURST_TRIG_TIME_HI)) << 32);
    const uint64_t cur = now();
    const uint64_t trig = (mode & KC705_BURST_MODE_IMMEDIATE_MASK) ? cur : trigReg;
    burstArmed_ = true;
    burstDone_ = false;
    if (mode & KC705_BURST_MODE_PLAY_MASK) {
        const uint8_t mask = uint8_t(readRaw(KC705_TX_CHAN_MASK) & 3);
        const uint8_t fmt = uint8_t(readRaw(KC705_TX_FORMAT) & 1);
        size_t len = readRaw(KC705_BURST_TX_LEN);
        if (!len || len > ddrTx_.size()) len = ddrTx_.size();
        uint32_t reps = readRaw(KC705_BURST_TX_REPEAT);
        if (reps == 0) reps = 1; // model limitation: endless loop is played once
        Seg proto = decodeSeg(ddrTx_.data(), len, mask, fmt);
        uint64_t t = trig;
        for (uint32_t r = 0; r < reps && proto.len; r++) {
            Seg s = proto;
            s.start = t;
            s.eob = r + 1 == reps;
            t += s.len * s.stride;
            segs_[s.start] = std::move(s);
        }
    }
    if (mode & KC705_BURST_MODE_CAPTURE_MASK) {
        capMask_ = orxStride() > 1 ? uint8_t(1) : uint8_t(readRaw(KC705_ORX_CHAN_MASK) & 3);
        capFmt_ = uint8_t(readRaw(KC705_ORX_FORMAT) & 1);
        const size_t nCh = popcount(capMask_);
        const size_t q = wireTimeQuantum(capFmt_, nCh);
        size_t n = nCh ? wireTimes(capFmt_, nCh, readRaw(KC705_BURST_ORX_LEN)) / q * q : 0;
        std::vector<int16_t> s[2];
        capStride_ = orxStride();
        genSamples(capMask_, trig, n, s, capStride_);
        ddrOrx_.assign(wireBytes(capFmt_, nCh, n), 0);
        const void *ins[2];
        size_t w = 0;
        for (unsigned ch = 0; ch < 2; ch++)
            if (capMask_ & (1u << ch)) ins[w++] = s[ch].data();
        pack(ins, 0, HostFormat::CS16, n, capFmt_, nCh, ddrOrx_.data(), 0);
        capTrig_ = trig;
        if (!opt_.realtime) advanceTo(trig + n * capStride_);
    } else if (!opt_.realtime && !orxOn_ && !segs_.empty()) {
        advanceTo(segs_.rbegin()->second.end());
    }
    burstArmed_ = false;
    burstDone_ = true;
}

size_t DeviceModel::produceOrx(uint8_t *buf, size_t cap, uint32_t payloadBytes, long waitUs)
{
    std::unique_lock<std::recursive_mutex> g(mu_);
    if (!orxOn_ || orxDone_) {
        g.unlock();
        if (opt_.realtime && waitUs > 0) std::this_thread::sleep_for(std::chrono::microseconds(std::min(waitUs, 10000L)));
        return 0;
    }
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_ORX_DATA;
    h.flags = KC705_PKT_FLAG_HAS_TIME;

    if (readback_) {
        const size_t nCh = popcount(capMask_);
        const uint32_t align = kc705_payload_align(capFmt_);
        size_t bytes = std::min<size_t>(std::max<uint32_t>(align, payloadBytes / align * align), ddrOrx_.size() - rbPos_);
        bytes = std::min(bytes, cap - KC705_PKT_HDR_BYTES) / align * align;
        h.chan_mask = capMask_;
        h.format = capFmt_;
        h.seq = orxSeq_++;
        h.length = uint32_t(bytes);
        h.timestamp = capTrig_ + wireTimes(capFmt_, nCh, rbPos_) * capStride_;
        if (orxFirst_) h.flags |= KC705_PKT_FLAG_SOB;
        orxFirst_ = false;
        std::memcpy(buf + KC705_PKT_HDR_BYTES, ddrOrx_.data() + rbPos_, bytes);
        rbPos_ += bytes;
        if (rbPos_ >= ddrOrx_.size()) {
            h.flags |= KC705_PKT_FLAG_EOB;
            readback_ = false;
            orxDone_ = true;
        }
        kc705_pkt_encode(buf, &h);
        return KC705_PKT_HDR_BYTES + bytes;
    }

    const uint64_t stride = orxStride();
    // as orx_decim.v: decimation runs on ORx slot 0 only
    const uint8_t mask = stride > 1 ? uint8_t(1) : uint8_t(readRaw(KC705_ORX_CHAN_MASK) & 3);
    const uint8_t fmt = uint8_t(readRaw(KC705_ORX_FORMAT) & 1);
    const size_t nCh = popcount(mask);
    if (!nCh) return 0;
    const uint32_t align = kc705_payload_align(fmt);
    const size_t q = wireTimeQuantum(fmt, nCh);
    uint32_t pb = std::max<uint32_t>(align, payloadBytes / align * align);
    pb = uint32_t(std::min<size_t>(pb, cap - KC705_PKT_HDR_BYTES) / align * align);
    size_t times = wireTimes(fmt, nCh, pb) / q * q;
    bool last = false;
    if (orxFinite_ && orxRemaining_ <= times) {
        times = (orxRemaining_ + q - 1) / q * q;
        last = true;
    }

    if (opt_.realtime) {
        // wait until the samples exist
        const double fs = sampleRate() * opt_.speed;
        for (;;) {
            uint64_t cur = now();
            if (cur >= orxNext_ + times * stride) break;
            double waitS = double(orxNext_ + times * stride - cur) / fs;
            if (waitS * 1e6 > double(waitUs)) {
                g.unlock();
                std::this_thread::sleep_for(std::chrono::microseconds(waitUs));
                return 0;
            }
            g.unlock();
            std::this_thread::sleep_for(std::chrono::duration<double>(waitS));
            g.lock();
            if (!orxOn_) return 0;
        }
    }

    if (pendingLost_) {
        orxNext_ += pendingLost_ * stride;
        pendingLost_ = 0;
        reg(KC705_ORX_OVERFLOWS)++;
        h.flags |= KC705_PKT_FLAG_DISCONT;
    }

    std::vector<int16_t> s[2];
    genSamples(mask, orxNext_, times, s, stride);
    const void *ins[2];
    size_t w = 0;
    for (unsigned ch = 0; ch < 2; ch++)
        if (mask & (1u << ch)) ins[w++] = s[ch].data();
    pack(ins, 0, HostFormat::CS16, times, fmt, nCh, buf + KC705_PKT_HDR_BYTES, 0);

    h.chan_mask = mask;
    h.format = fmt;
    h.seq = orxSeq_++;
    h.length = uint32_t(wireBytes(fmt, nCh, times));
    h.timestamp = orxNext_;
    if (orxFirst_) h.flags |= KC705_PKT_FLAG_SOB;
    orxFirst_ = false;
    if (last) {
        h.flags |= KC705_PKT_FLAG_EOB;
        orxDone_ = true;
        orxOn_ = false;
        writeRaw(KC705_ORX_CTRL, 0);
    }
    orxNext_ += times * stride;
    if (orxFinite_) orxRemaining_ -= std::min<uint64_t>(orxRemaining_, times);
    advanceTo(opt_.realtime ? now() : orxNext_);
    kc705_pkt_encode(buf, &h);
    return KC705_PKT_HDR_BYTES + h.length;
}

} // namespace sim
} // namespace kc705
