// Transport-independent sample streams: packet framing, sequence checks, timestamps, format conversion.
// Return codes and flags use the same values as SoapySDR so the Soapy layer can pass them through.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "kc705/Convert.hpp"
#include "kc705/Transport.hpp"
#include "kc705/kc705_packet.h"

namespace kc705 {

// Same values as SoapySDR/Errors.h and SoapySDR/Constants.h
enum StreamCode {
    kTimeout = -1,
    kStreamError = -2,
    kCorruption = -3,
    kOverflow = -4,
    kNotSupported = -5,
    kTimeError = -6,
    kUnderflow = -7,
};
enum StreamFlag {
    kFlagEndBurst = 1 << 1,
    kFlagHasTime = 1 << 2,
    kFlagEndAbrupt = 1 << 3,
    kFlagOnePacket = 1 << 4,
    kFlagMoreFragments = 1 << 5,
};

struct StreamStats {
    uint64_t packets = 0, samples = 0, seqErrors = 0, overflows = 0, badPackets = 0;
};

class RxStream {
public:
    // chans: ORx channel numbers (0/1). wireFormat: KC705_FORMAT_SC16/SC12.
    RxStream(Transport &t, std::vector<size_t> chans, HostFormat hf, uint8_t wireFormat, uint32_t payloadBytes);
    ~RxStream();

    // Program and enable the ORx engine. numSamps 0 = continuous. timed: start at `ticks`.
    void start(bool timed = false, uint64_t ticks = 0, uint64_t numSamps = 0);
    void stop();
    bool running() const { return running_; }

    // Read up to n samples per channel. Returns samples read or a negative StreamCode.
    int read(void *const *buffs, size_t n, int &flags, uint64_t &ticks, long timeoutUs);

    // Zero-copy access (one channel, host format equal to wire format). Returns samples available or StreamCode.
    int acquire(const void *&buff, int &flags, uint64_t &ticks, long timeoutUs);
    void release();

    size_t mtu() const; // samples per packet
    const StreamStats &stats() const { return stats_; }
    uint8_t chanMask() const { return mask_; }
    // device ticks between consecutive samples: 2^ORX.DECIM (read at start)
    uint64_t tickStride() const { return stride_; }

private:
    int fetch(long timeoutUs);
    uint64_t stride_ = 1;

    Transport &t_;
    std::vector<size_t> chans_;
    HostFormat hf_;
    uint8_t wf_;
    uint8_t mask_;
    uint32_t payloadBytes_;
    std::unique_ptr<RxLink> link_;
    std::vector<uint8_t> buf_;
    kc705_pkt_hdr_t hdr_{};
    size_t pktTimes_ = 0, pktPos_ = 0; // sample times in held packet, consumed so far
    bool havePkt_ = false, running_ = false, expectSeqValid_ = false, pendingOverflow_ = false;
    uint32_t expectSeq_ = 0;
    StreamStats stats_;
};

class TxStream {
public:
    TxStream(Transport &t, std::vector<size_t> chans, HostFormat hf, uint8_t wireFormat);
    ~TxStream();

    void start();
    void stop();
    bool running() const { return running_; }

    // Write n samples per channel. kFlagHasTime: first sample at ticks. kFlagEndBurst: last samples of a burst.
    // Samples are staged into full packets; a packet is sent when full, on end of burst, or before a timed write.
    int write(const void *const *buffs, size_t n, int flags, uint64_t ticks, long timeoutUs);
    // Send any staged samples now (zero padded to the payload alignment).
    int flush(long timeoutUs, bool eob);

    // Poll FPGA counters for async events (underflow, late, end of burst ack).
    int readStatus(int &flags, uint64_t &ticks, long timeoutUs);

    size_t mtu() const { return maxTimes_; }
    const StreamStats &stats() const { return stats_; }

    // Used by the burst loader: no SOB/EOB/time semantics, just send raw payload.
    void setRawMode(bool raw) { raw_ = raw; }
    // device ticks between consecutive samples: 2^TX.INTERP (read at start)
    uint64_t tickStride() const { return stride_; }

private:
    uint64_t stride_ = 1;
    bool sendStaged(long timeoutUs, bool eob);

    Transport &t_;
    std::vector<size_t> chans_;
    HostFormat hf_;
    uint8_t wf_;
    uint8_t mask_;
    std::unique_ptr<TxLink> link_;
    std::vector<uint8_t> pkt_;
    size_t maxTimes_ = 0, quantum_ = 1;
    size_t staged_ = 0;      // sample times in pkt_
    bool stagedHasTime_ = false;
    uint64_t stagedTicks_ = 0;
    bool inBurst_ = false, running_ = false, raw_ = false;
    uint32_t seq_ = 0;
    uint32_t eobAcks_ = 0;
    StreamStats stats_;
};

} // namespace kc705
