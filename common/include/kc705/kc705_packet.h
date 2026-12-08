/* KC705 data packet header (docs/protocol.md section 1). Shared by host, firmware and test benches. */
#ifndef KC705_PACKET_H
#define KC705_PACKET_H

#include <stdint.h>
#include <string.h>

#include "kc705_regmap.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    KC705_PKT_TYPE_ORX_DATA = 0,
    KC705_PKT_TYPE_TX_DATA = 1,
    KC705_PKT_TYPE_TX_CREDIT = 2,
    KC705_PKT_TYPE_EVENT = 3,
};

#define KC705_PKT_FLAG_SOB (1u << 16)
#define KC705_PKT_FLAG_EOB (1u << 17)
#define KC705_PKT_FLAG_HAS_TIME (1u << 18)
#define KC705_PKT_FLAG_DISCONT (1u << 19)

/* Largest payload either transport uses: PCIe DMA block. */
#define KC705_PKT_MAX_PAYLOAD (1u << 20)

typedef struct {
    uint8_t type;       /* KC705_PKT_TYPE_* */
    uint8_t chan_mask;  /* bit n = channel n */
    uint8_t format;     /* KC705_FORMAT_SC16 / SC12 */
    uint32_t flags;     /* KC705_PKT_FLAG_* (bits 16+ of word 1) */
    uint32_t seq;
    uint32_t length;    /* payload bytes */
    uint64_t timestamp; /* sample count of first sample */
    uint32_t credit;    /* TX_CREDIT: free Tx FIFO bytes */
} kc705_pkt_hdr_t;

static inline void kc705_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint32_t kc705_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void kc705_pkt_encode(uint8_t *buf, const kc705_pkt_hdr_t *h)
{
    uint32_t w1 = (uint32_t)(h->type & 0xF) | ((uint32_t)(h->chan_mask & 0xF) << 4) |
                  ((uint32_t)(h->format & 0xF) << 8) | (h->flags & 0xFFFF0000u);
    kc705_put32(buf + 0, (KC705_PKT_MAGIC << 16) | KC705_PKT_VERSION);
    kc705_put32(buf + 4, w1);
    kc705_put32(buf + 8, h->seq);
    kc705_put32(buf + 12, h->length);
    kc705_put32(buf + 16, (uint32_t)h->timestamp);
    kc705_put32(buf + 20, (uint32_t)(h->timestamp >> 32));
    kc705_put32(buf + 24, h->credit);
    kc705_put32(buf + 28, 0);
}

/* Returns 0 on success, -1 bad magic, -2 bad version, -3 length too large for nbytes, -4 misaligned length. */
static inline int kc705_pkt_decode(const uint8_t *buf, uint32_t nbytes, kc705_pkt_hdr_t *h)
{
    uint32_t w0, w1;
    if (nbytes < KC705_PKT_HDR_BYTES) return -3;
    w0 = kc705_get32(buf);
    if ((w0 >> 16) != KC705_PKT_MAGIC) return -1;
    if ((w0 & 0xFFFF) != KC705_PKT_VERSION) return -2;
    w1 = kc705_get32(buf + 4);
    h->type = (uint8_t)(w1 & 0xF);
    h->chan_mask = (uint8_t)((w1 >> 4) & 0xF);
    h->format = (uint8_t)((w1 >> 8) & 0xF);
    h->flags = w1 & 0xFFFF0000u;
    h->seq = kc705_get32(buf + 8);
    h->length = kc705_get32(buf + 12);
    h->timestamp = (uint64_t)kc705_get32(buf + 16) | ((uint64_t)kc705_get32(buf + 20) << 32);
    h->credit = kc705_get32(buf + 24);
    if (h->length % KC705_PKT_PAYLOAD_ALIGN) return -4;
    if (h->length > nbytes - KC705_PKT_HDR_BYTES) return -3;
    return 0;
}

static inline unsigned kc705_popcount4(unsigned m)
{
    return (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1);
}

/* Bytes per sample time (all enabled channels) times 4, to stay integral for sc12 (3 bytes/complex sample). */
static inline uint32_t kc705_bytes_x4_per_time(uint8_t format, uint8_t chan_mask)
{
    uint32_t n = kc705_popcount4(chan_mask);
    return format == KC705_FORMAT_SC12 ? n * 12u : n * 16u;
}

/* Payload alignment unit in bytes for a format (16, or 48 for sc12). */
static inline uint32_t kc705_payload_align(uint8_t format)
{
    return format == KC705_FORMAT_SC12 ? 48u : 16u;
}

#ifdef __cplusplus
}
#endif

#endif /* KC705_PACKET_H */
