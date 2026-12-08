"""Python reference model of the KC705 packet format (docs/protocol.md) for the cocotb benches."""
import struct

MAGIC = 0xC705
VERSION = 0x0001
T_ORX, T_TX, T_CREDIT = 0, 1, 2


def sc16_to_sc12_words(words128):
    """list of 128-bit ints (sc16) -> list of 128-bit ints (sc12), len must be a multiple of 4."""
    assert len(words128) % 4 == 0
    out = []
    for g in range(0, len(words128), 4):
        bits = 0
        n = 0
        for w in words128[g:g + 4]:
            for k in range(4):
                s = (w >> (32 * k)) & 0xFFFFFFFF
                i12 = (s >> 4) & 0xFFF
                q12 = (s >> 20) & 0xFFF
                bits |= (i12 | (q12 << 12)) << n
                n += 24
        for k in range(3):
            out.append((bits >> (128 * k)) & ((1 << 128) - 1))
    return out


def sc12_to_sc16_words(words128):
    assert len(words128) % 3 == 0
    out = []
    for g in range(0, len(words128), 3):
        bits = 0
        for k, w in enumerate(words128[g:g + 3]):
            bits |= w << (128 * k)
        for j in range(4):
            w = 0
            for k in range(4):
                s24 = (bits >> (24 * (4 * j + k))) & 0xFFFFFF
                i = (s24 & 0xFFF) << 4
                q = ((s24 >> 12) & 0xFFF) << 4
                w |= (i | (q << 16)) << (32 * k)
            out.append(w)
    return out


def make_header(ptype, seq, length, ts=0, chan_mask=3, fmt=0, sob=0, eob=0, has_time=0, discont=0, credit=0):
    w1 = (ptype & 0xF) | (chan_mask << 4) | (fmt << 8) | (sob << 16) | (eob << 17) | (has_time << 18) | (discont << 19)
    return struct.pack("<8I", (MAGIC << 16) | VERSION, w1, seq & 0xFFFFFFFF, length,
                       ts & 0xFFFFFFFF, ts >> 32, credit, 0)


def parse_header(b):
    w = struct.unpack("<8I", b[:32])
    return dict(magic=w[0] >> 16, version=w[0] & 0xFFFF, type=w[1] & 0xF, chan_mask=(w[1] >> 4) & 0xF,
                fmt=(w[1] >> 8) & 0xF, sob=(w[1] >> 16) & 1, eob=(w[1] >> 17) & 1,
                has_time=(w[1] >> 18) & 1, discont=(w[1] >> 19) & 1, seq=w[2], length=w[3],
                ts=w[4] | (w[5] << 32), credit=w[6], rsvd=w[7])


def words_to_bytes(words128):
    return b"".join(w.to_bytes(16, "little") for w in words128)


def bytes_to_words(b):
    assert len(b) % 16 == 0
    return [int.from_bytes(b[i:i + 16], "little") for i in range(0, len(b), 16)]


def sample(t, ch):
    """Deterministic test sample for time t, channel ch (32-bit {Q,I}); information in the top 12 bits."""
    i = (((t * 2 + ch) & 0xFFF) << 4) | ((t + ch) & 0xF)
    q = ((((t * 7) + 3 * ch) & 0xFFF) << 4) | ((t >> 4) & 0xF)
    return (q << 16) | i


def orx_word(t, chans):
    """128-bit cpack word starting at sample time t: 2 channels -> t,t+1; 1 channel -> t..t+3."""
    w = 0
    k = 0
    per = 4 // len(chans)
    for dt in range(per):
        for ch in chans:
            w |= sample(t + dt, ch) << (32 * k)
            k += 1
    return w
