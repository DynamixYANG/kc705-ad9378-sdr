// Packet framer for byte streams: the XDMA C2H reads do not have to line up with packets (a packet larger
// than one C2H descriptor is returned across reads, padded descriptors add filler, and data left in the C2H
// path from an earlier stream comes first). Packets are found by their header (magic, version, aligned
// length, all 16-byte aligned on the wire); anything that is not a header where one is expected is skipped
// 16 bytes at a time and counted.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "kc705/kc705_packet.h"

namespace kc705 {

class PacketFramer {
public:
    explicit PacketFramer(size_t maxPacket) : max_(maxPacket) {}

    void push(const uint8_t *p, size_t n)
    {
        if (head_ > 0 && head_ >= buf_.size() / 2) {
            buf_.erase(buf_.begin(), buf_.begin() + std::ptrdiff_t(head_));
            head_ = 0;
        }
        buf_.insert(buf_.end(), p, p + n);
    }

    // Next whole packet (header + payload) copied to out; 0 if more bytes are needed.
    size_t pop(uint8_t *out, size_t cap)
    {
        for (;;) {
            size_t avail = buf_.size() - head_;
            if (avail < KC705_PKT_HDR_BYTES) return 0;
            const uint8_t *h = buf_.data() + head_;
            uint32_t w0 = kc705_get32(h), len = kc705_get32(h + 12);
            size_t total = KC705_PKT_HDR_BYTES + size_t(len);
            bool ok = (w0 >> 16) == KC705_PKT_MAGIC && (w0 & 0xFFFF) == KC705_PKT_VERSION &&
                      len % KC705_PKT_PAYLOAD_ALIGN == 0 && total <= max_;
            if (!ok) {
                head_ += 16;
                skipped_ += 16;
                continue;
            }
            if (avail < total) return 0;
            size_t n = total < cap ? total : cap;
            std::memcpy(out, h, n);
            head_ += total;
            packets_++;
            return n;
        }
    }

    void clear()
    {
        buf_.clear();
        head_ = 0;
    }
    size_t buffered() const { return buf_.size() - head_; }
    uint64_t skippedBytes() const { return skipped_; }
    uint64_t packets() const { return packets_; }

private:
    size_t max_;
    std::vector<uint8_t> buf_;
    size_t head_ = 0;
    uint64_t skipped_ = 0, packets_ = 0;
};

} // namespace kc705
