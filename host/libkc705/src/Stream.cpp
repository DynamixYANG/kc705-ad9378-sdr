#include "kc705/Stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

#include "kc705/kc705_regmap.h"

namespace kc705 {

static uint8_t maskOf(const std::vector<size_t> &chans)
{
    if (chans.empty()) throw Error("stream needs at least one channel");
    uint8_t m = 0;
    for (size_t c : chans) {
        if (c > 1) throw Error("channel " + std::to_string(c) + " out of range (0-1)");
        if (m & (1u << c)) throw Error("channel listed twice");
        m |= uint8_t(1u << c);
    }
    return m;
}

// The wire carries channels in ascending order; map host buffer i -> wire position.
static std::vector<size_t> wireOrder(const std::vector<size_t> &chans)
{
    std::vector<size_t> sorted = chans;
    std::sort(sorted.begin(), sorted.end());
    std::vector<size_t> pos(chans.size());
    for (size_t i = 0; i < chans.size(); i++)
        pos[i] = size_t(std::find(sorted.begin(), sorted.end(), chans[i]) - sorted.begin());
    return pos;
}

// ---------------------------------------------------------------------------------------------- RxStream

RxStream::RxStream(Transport &t, std::vector<size_t> chans, HostFormat hf, uint8_t wf, uint32_t payloadBytes)
    : t_(t), chans_(std::move(chans)), hf_(hf), wf_(wf), mask_(maskOf(chans_)), payloadBytes_(payloadBytes)
{
    if (wf_ != KC705_FORMAT_SC16 && wf_ != KC705_FORMAT_SC12) throw Error("bad wire format");
    const uint32_t align = kc705_payload_align(wf_);
    if (payloadBytes_ == 0) payloadBytes_ = 8192;
    payloadBytes_ = std::max<uint32_t>(align, payloadBytes_ / align * align);
}

RxStream::~RxStream()
{
    try {
        stop();
    } catch (...) {
    }
}

void RxStream::start(bool timed, uint64_t ticks, uint64_t numSamps)
{
    stop();
    StreamConfig cfg;
    cfg.chanMask = mask_;
    cfg.format = wf_;
    cfg.payloadBytes = payloadBytes_;
    link_ = t_.openRx(cfg);
    buf_.resize(link_->maxPacket());
    t_.write32(KC705_ORX_CHAN_MASK, mask_);
    t_.write32(KC705_ORX_FORMAT, wf_);
    stride_ = uint64_t(1) << (t_.read32(KC705_ORX_DECIM) & 3);
    write64(t_, KC705_ORX_NUM_SAMPS_LO, numSamps);
    write64(t_, KC705_ORX_START_TIME_LO, ticks);
    t_.write32(KC705_ORX_CTRL, KC705_ORX_CTRL_ENABLE_MASK | (timed ? KC705_ORX_CTRL_TIMED_MASK : 0));
    havePkt_ = false;
    expectSeqValid_ = false;
    pendingOverflow_ = false;
    running_ = true;
}

void RxStream::stop()
{
    if (!running_) return;
    t_.write32(KC705_ORX_CTRL, KC705_ORX_CTRL_FLUSH_MASK);
    running_ = false;
    link_.reset();
    havePkt_ = false;
}

size_t RxStream::mtu() const { return wireTimes(wf_, chans_.size(), payloadBytes_); }

// Make sure a packet with unread samples is held. Returns 1, or a StreamCode.
int RxStream::fetch(long timeoutUs)
{
    if (havePkt_ && pktPos_ < pktTimes_) return 1;
    havePkt_ = false;
    if (!running_ || !link_) return kStreamError;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(timeoutUs);
    for (;;) {
        long left = long(std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count());
        size_t n = link_->recv(buf_.data(), buf_.size(), std::max(0L, left));
        if (n == 0) return kTimeout;
        if (kc705_pkt_decode(buf_.data(), uint32_t(n), &hdr_) != 0 || hdr_.type != KC705_PKT_TYPE_ORX_DATA) {
            stats_.badPackets++;
            continue;
        }
        stats_.packets++;
        bool lost = false;
        if (expectSeqValid_ && hdr_.seq != expectSeq_) {
            stats_.seqErrors++;
            lost = true;
        }
        if (hdr_.flags & KC705_PKT_FLAG_DISCONT) lost = true;
        expectSeq_ = hdr_.seq + 1;
        expectSeqValid_ = true;
        if (hdr_.chan_mask != mask_ || hdr_.format != wf_) {
            stats_.badPackets++;
            continue;
        }
        pktTimes_ = wireTimes(wf_, chans_.size(), hdr_.length);
        pktPos_ = 0;
        havePkt_ = true;
        if (lost) {
            stats_.overflows++;
            pendingOverflow_ = true;
        }
        return 1;
    }
}

int RxStream::read(void *const *buffs, size_t n, int &flags, uint64_t &ticks, long timeoutUs)
{
    flags = 0;
    int r = fetch(timeoutUs);
    if (r < 0) return r;
    if (pendingOverflow_) {
        // report the gap once; the next call returns the data with its (new) timestamp
        pendingOverflow_ = false;
        return kOverflow;
    }
    const size_t nChans = chans_.size();
    const size_t take = std::min(n, pktTimes_ - pktPos_);
    static thread_local std::vector<void *> ordered;
    ordered.assign(nChans, nullptr);
    const std::vector<size_t> pos = wireOrder(chans_);
    for (size_t i = 0; i < nChans; i++) ordered[pos[i]] = buffs[i];
    unpack(buf_.data() + KC705_PKT_HDR_BYTES, wf_, nChans, pktPos_, take, hf_, ordered.data(), 0);
    ticks = hdr_.timestamp + pktPos_ * stride_;
    flags |= kFlagHasTime;
    pktPos_ += take;
    if (pktPos_ < pktTimes_) flags |= kFlagMoreFragments;
    else if (hdr_.flags & KC705_PKT_FLAG_EOB) flags |= kFlagEndBurst;
    stats_.samples += take;
    return int(take);
}

int RxStream::acquire(const void *&buff, int &flags, uint64_t &ticks, long timeoutUs)
{
    const bool same = (wf_ == KC705_FORMAT_SC16 && hf_ == HostFormat::CS16) || (wf_ == KC705_FORMAT_SC12 && hf_ == HostFormat::CS12);
    if (!same || chans_.size() != 1) return kNotSupported;
    flags = 0;
    int r = fetch(timeoutUs);
    if (r < 0) return r;
    if (pendingOverflow_) {
        pendingOverflow_ = false;
        return kOverflow;
    }
    buff = buf_.data() + KC705_PKT_HDR_BYTES + wireBytes(wf_, 1, pktPos_);
    ticks = hdr_.timestamp + pktPos_ * stride_;
    flags = kFlagHasTime | ((hdr_.flags & KC705_PKT_FLAG_EOB) ? kFlagEndBurst : 0);
    int avail = int(pktTimes_ - pktPos_);
    stats_.samples += size_t(avail);
    return avail;
}

void RxStream::release() { pktPos_ = pktTimes_; }

// ---------------------------------------------------------------------------------------------- TxStream

TxStream::TxStream(Transport &t, std::vector<size_t> chans, HostFormat hf, uint8_t wf)
    : t_(t), chans_(std::move(chans)), hf_(hf), wf_(wf), mask_(maskOf(chans_))
{
    if (wf_ != KC705_FORMAT_SC16 && wf_ != KC705_FORMAT_SC12) throw Error("bad wire format");
}

TxStream::~TxStream()
{
    try {
        stop();
    } catch (...) {
    }
}

void TxStream::start()
{
    stop();
    StreamConfig cfg;
    cfg.chanMask = mask_;
    cfg.format = wf_;
    link_ = t_.openTx(cfg);
    quantum_ = wireTimeQuantum(wf_, chans_.size());
    maxTimes_ = wireTimes(wf_, chans_.size(), link_->maxPayload()) / quantum_ * quantum_;
    if (maxTimes_ == 0) throw Error("Tx payload too small");
    pkt_.assign(KC705_PKT_HDR_BYTES + wireBytes(wf_, chans_.size(), maxTimes_), 0);
    t_.write32(KC705_TX_CHAN_MASK, mask_);
    t_.write32(KC705_TX_FORMAT, wf_);
    stride_ = uint64_t(1) << (t_.read32(KC705_TX_INTERP) & 3);
    t_.write32(KC705_TX_CTRL, KC705_TX_CTRL_ENABLE_MASK);
    // read-to-clear counters, remember the EOB ack baseline
    t_.write32(KC705_TX_UNDERFLOWS, 0);
    t_.write32(KC705_TX_LATE, 0);
    eobAcks_ = t_.read32(KC705_TX_EOB_ACKS);
    staged_ = 0;
    seq_ = 0;
    inBurst_ = false;
    running_ = true;
}

void TxStream::stop()
{
    if (!running_) return;
    try {
        if (staged_) sendStaged(100000, true);
    } catch (...) {
    }
    t_.write32(KC705_TX_CTRL, 0);
    running_ = false;
    link_.reset();
}

bool TxStream::sendStaged(long timeoutUs, bool eob)
{
    const size_t nChans = chans_.size();
    size_t times = staged_;
    if (times % quantum_) {
        size_t padded = (times / quantum_ + 1) * quantum_;
        std::memset(pkt_.data() + KC705_PKT_HDR_BYTES + wireBytes(wf_, nChans, times), 0,
                    wireBytes(wf_, nChans, padded - times));
        times = padded;
    }
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_TX_DATA;
    h.chan_mask = mask_;
    h.format = wf_;
    h.seq = seq_;
    h.length = uint32_t(wireBytes(wf_, nChans, times));
    h.timestamp = stagedHasTime_ ? stagedTicks_ : 0;
    if (!raw_) {
        if (!inBurst_) h.flags |= KC705_PKT_FLAG_SOB;
        if (stagedHasTime_) h.flags |= KC705_PKT_FLAG_HAS_TIME;
        if (eob) h.flags |= KC705_PKT_FLAG_EOB;
    }
    kc705_pkt_encode(pkt_.data(), &h);
    if (!link_->send(pkt_.data(), KC705_PKT_HDR_BYTES + h.length, timeoutUs)) return false;
    seq_++;
    stats_.packets++;
    stats_.samples += staged_;
    inBurst_ = !eob;
    staged_ = 0;
    stagedHasTime_ = false;
    return true;
}

int TxStream::flush(long timeoutUs, bool eob)
{
    if (!running_) return kStreamError;
    if (staged_ == 0 && !eob) return 0;
    if (staged_ == 0) {
        // EOB with no data: send one zero quantum to close the burst
        if (!inBurst_) return 0;
        std::memset(pkt_.data() + KC705_PKT_HDR_BYTES, 0, wireBytes(wf_, chans_.size(), quantum_));
        staged_ = quantum_;
    }
    return sendStaged(timeoutUs, eob) ? 0 : kTimeout;
}

int TxStream::write(const void *const *buffs, size_t n, int flags, uint64_t ticks, long timeoutUs)
{
    if (!running_) return kStreamError;
    const size_t nChans = chans_.size();
    const bool hasTime = (flags & kFlagHasTime) != 0;
    const bool eob = (flags & kFlagEndBurst) != 0;

    // A timed write starts a new packet unless it continues the staged one exactly.
    if (hasTime && staged_ && !(stagedHasTime_ && stagedTicks_ + staged_ * stride_ == ticks)) {
        if (!sendStaged(timeoutUs, false)) return kTimeout;
    }
    static thread_local std::vector<const void *> ordered;
    ordered.assign(nChans, nullptr);
    const std::vector<size_t> pos = wireOrder(chans_);
    for (size_t i = 0; i < nChans; i++) ordered[pos[i]] = buffs[i];

    size_t done = 0;
    while (done < n) {
        if (staged_ == 0) {
            stagedHasTime_ = hasTime && !raw_;
            stagedTicks_ = ticks + done * stride_;
        }
        const size_t take = std::min(n - done, maxTimes_ - staged_);
        pack(ordered.data(), done, hf_, take, wf_, nChans, pkt_.data() + KC705_PKT_HDR_BYTES, staged_);
        staged_ += take;
        done += take;
        const bool last = done == n;
        if (staged_ == maxTimes_ || (last && eob)) {
            if (!sendStaged(timeoutUs, last && eob)) {
                // keep what was staged for the next call; report what was accepted before this packet
                staged_ -= take;
                done -= take;
                return done ? int(done) : kTimeout;
            }
        }
    }
    if (n == 0 && eob) {
        int r = flush(timeoutUs, true);
        if (r < 0) return r;
    }
    return int(done);
}

int TxStream::readStatus(int &flags, uint64_t &ticks, long timeoutUs)
{
    flags = 0;
    ticks = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(timeoutUs);
    for (;;) {
        uint32_t u = t_.read32(KC705_TX_UNDERFLOWS);
        if (u) {
            t_.write32(KC705_TX_UNDERFLOWS, 0);
            return kUnderflow;
        }
        uint32_t l = t_.read32(KC705_TX_LATE);
        if (l) {
            t_.write32(KC705_TX_LATE, 0);
            return kTimeError;
        }
        uint32_t a = t_.read32(KC705_TX_EOB_ACKS);
        if (a != eobAcks_) {
            eobAcks_++;
            flags = kFlagEndBurst;
            return 0;
        }
        if (std::chrono::steady_clock::now() >= deadline) return kTimeout;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
}

} // namespace kc705
