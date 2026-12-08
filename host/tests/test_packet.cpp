#include <gtest/gtest.h>

#include "kc705/kc705_packet.h"

TEST(Packet, RoundTrip)
{
    uint8_t buf[64] = {};
    kc705_pkt_hdr_t h{};
    h.type = KC705_PKT_TYPE_TX_DATA;
    h.chan_mask = 3;
    h.format = KC705_FORMAT_SC12;
    h.flags = KC705_PKT_FLAG_SOB | KC705_PKT_FLAG_HAS_TIME;
    h.seq = 0xDEADBEEF;
    h.length = 32;
    h.timestamp = 0x0123456789ABCDEFull;
    h.credit = 4096;
    kc705_pkt_encode(buf, &h);
    // word 0: magic 0xC705, version 1, little endian
    EXPECT_EQ(buf[0], 0x01);
    EXPECT_EQ(buf[1], 0x00);
    EXPECT_EQ(buf[2], 0x05);
    EXPECT_EQ(buf[3], 0xC7);
    kc705_pkt_hdr_t d{};
    ASSERT_EQ(kc705_pkt_decode(buf, sizeof(buf), &d), 0);
    EXPECT_EQ(d.type, h.type);
    EXPECT_EQ(d.chan_mask, 3);
    EXPECT_EQ(d.format, KC705_FORMAT_SC12);
    EXPECT_EQ(d.flags, h.flags);
    EXPECT_EQ(d.seq, h.seq);
    EXPECT_EQ(d.length, 32u);
    EXPECT_EQ(d.timestamp, h.timestamp);
    EXPECT_EQ(d.credit, 4096u);
    EXPECT_EQ(kc705_get32(buf + 28), 0u);
}

TEST(Packet, Rejects)
{
    uint8_t buf[64] = {};
    kc705_pkt_hdr_t h{};
    h.length = 16;
    kc705_pkt_encode(buf, &h);
    kc705_pkt_hdr_t d;
    EXPECT_EQ(kc705_pkt_decode(buf, 40, &d), -3); // payload truncated
    EXPECT_EQ(kc705_pkt_decode(buf, 20, &d), -3); // header truncated
    buf[3] = 0x00;
    EXPECT_EQ(kc705_pkt_decode(buf, 64, &d), -1);
    kc705_pkt_encode(buf, &h);
    buf[0] = 2;
    EXPECT_EQ(kc705_pkt_decode(buf, 64, &d), -2);
    h.length = 8;
    kc705_pkt_encode(buf, &h);
    EXPECT_EQ(kc705_pkt_decode(buf, 64, &d), -4);
}

TEST(Packet, HeaderIs32Bytes) { EXPECT_EQ(KC705_PKT_HDR_BYTES, 32u); }
