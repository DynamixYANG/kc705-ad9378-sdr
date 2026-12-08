/* kc705-cfgd mailbox RPC framing (docs/protocol.md section 4). Shared by host and firmware. */
#ifndef KC705_RPC_H
#define KC705_RPC_H

#include <stdint.h>
#include <string.h>

#include "kc705_regmap.h"
#include "kc705_rpc_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KC705_RPC_STR32_WORDS 8u
#define KC705_RPC_MAX_ARGS (KC705_MBOX_REQ_BUF_COUNT - 2u)
#define KC705_RPC_MAX_REPLY (KC705_MBOX_RESP_BUF_COUNT - 2u)

/* Word offsets inside the mailbox, relative to MBOX base. */
#define KC705_MBOX_REQ_WORD(i) (KC705_MBOX_REQ_BUF + 4u * (i))
#define KC705_MBOX_RESP_WORD(i) (KC705_MBOX_RESP_BUF + 4u * (i))

static inline uint32_t kc705_rpc_hdr(uint16_t seq, uint16_t code) { return ((uint32_t)seq << 16) | code; }
static inline uint16_t kc705_rpc_hdr_seq(uint32_t w) { return (uint16_t)(w >> 16); }
static inline uint16_t kc705_rpc_hdr_code(uint32_t w) { return (uint16_t)(w & 0xFFFF); }

/* Pack a NUL-padded ASCII string (max 31 chars) into 8 little-endian words. */
static inline void kc705_rpc_put_str32(uint32_t *w, const char *s)
{
    uint8_t b[32];
    unsigned i;
    memset(b, 0, sizeof(b));
    if (s) {
        size_t n = strlen(s);
        if (n > 31) n = 31;
        memcpy(b, s, n);
    }
    for (i = 0; i < 8; i++)
        w[i] = (uint32_t)b[4 * i] | ((uint32_t)b[4 * i + 1] << 8) | ((uint32_t)b[4 * i + 2] << 16) |
               ((uint32_t)b[4 * i + 3] << 24);
}

/* Unpack 8 words into a NUL-terminated string (out must hold 32 bytes). */
static inline void kc705_rpc_get_str32(const uint32_t *w, char *out)
{
    unsigned i;
    for (i = 0; i < 8; i++) {
        out[4 * i] = (char)w[i];
        out[4 * i + 1] = (char)(w[i] >> 8);
        out[4 * i + 2] = (char)(w[i] >> 16);
        out[4 * i + 3] = (char)(w[i] >> 24);
    }
    out[31] = 0;
}

#ifdef __cplusplus
}
#endif

#endif /* KC705_RPC_H */
