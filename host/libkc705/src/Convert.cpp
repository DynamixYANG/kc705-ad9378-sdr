#include "kc705/Convert.hpp"

#include <cstring>

#include "kc705/Transport.hpp"
#include "kc705/kc705_regmap.h"

namespace kc705 {

HostFormat parseHostFormat(const std::string &s)
{
    if (s == "CF32") return HostFormat::CF32;
    if (s == "CS16") return HostFormat::CS16;
    if (s == "CS12") return HostFormat::CS12;
    throw Error("unsupported stream format " + s + " (use CF32, CS16 or CS12)");
}

size_t hostBytesPerSample(HostFormat f)
{
    switch (f) {
    case HostFormat::CF32: return 8;
    case HostFormat::CS16: return 4;
    case HostFormat::CS12: return 3;
    }
    return 0;
}

std::string hostFormatName(HostFormat f)
{
    switch (f) {
    case HostFormat::CF32: return "CF32";
    case HostFormat::CS16: return "CS16";
    case HostFormat::CS12: return "CS12";
    }
    return "?";
}

size_t wireBytes(uint8_t wf, size_t nChans, size_t nTimes)
{
    size_t samples = nChans * nTimes;
    return wf == KC705_FORMAT_SC12 ? (samples * 3) : samples * 4;
}

size_t wireTimes(uint8_t wf, size_t nChans, size_t bytes)
{
    return wf == KC705_FORMAT_SC12 ? bytes / (3 * nChans) : bytes / (4 * nChans);
}

size_t wireTimeQuantum(uint8_t wf, size_t nChans)
{
    // sc16: 16 bytes = 4 samples; sc12: 48 bytes = 16 samples
    size_t samples = wf == KC705_FORMAT_SC12 ? 16 : 4;
    size_t q = 1;
    while ((q * nChans) % samples) q++;
    return q;
}

namespace {

// Complex sample k of a wire sc12 stream: 3 bytes, I in bits 11:0, Q in bits 23:12 (little endian).
inline void getSc12(const uint8_t *p, size_t k, int16_t &i, int16_t &q)
{
    const uint8_t *b = p + 3 * k;
    uint32_t v = uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16);
    i = int16_t(uint16_t((v & 0xFFF) << 4)) >> 4;
    q = int16_t(uint16_t(((v >> 12) & 0xFFF) << 4)) >> 4;
}

inline void putSc12(uint8_t *p, size_t k, int16_t i, int16_t q)
{
    uint8_t *b = p + 3 * k;
    uint32_t v = (uint32_t(uint16_t(i)) & 0xFFF) | ((uint32_t(uint16_t(q)) & 0xFFF) << 12);
    b[0] = uint8_t(v);
    b[1] = uint8_t(v >> 8);
    b[2] = uint8_t(v >> 16);
}

inline int16_t sat16(float x)
{
    if (x >= 32767.f) return 32767;
    if (x <= -32768.f) return -32768;
    return int16_t(x >= 0 ? x + 0.5f : x - 0.5f);
}

inline int16_t sat12(int v)
{
    if (v > 2047) return 2047;
    if (v < -2048) return -2048;
    return int16_t(v);
}

constexpr float kScale16 = 1.0f / 32768.0f;
constexpr float kScale12 = 1.0f / 2048.0f;

} // namespace

void unpack(const uint8_t *payload, uint8_t wf, size_t nChans, size_t wireOffset, size_t nTimes, HostFormat hf,
            void *const *outs, size_t hostOffset)
{
    for (size_t c = 0; c < nChans; c++) {
        if (wf == KC705_FORMAT_SC16) {
            const int16_t *in = reinterpret_cast<const int16_t *>(payload) + 2 * (wireOffset * nChans + c);
            const size_t stride = 2 * nChans;
            switch (hf) {
            case HostFormat::CS16: {
                int16_t *o = static_cast<int16_t *>(outs[c]) + 2 * hostOffset;
                if (nChans == 1) {
                    std::memcpy(o, in, nTimes * 4);
                } else {
                    for (size_t t = 0; t < nTimes; t++) {
                        o[2 * t] = in[t * stride];
                        o[2 * t + 1] = in[t * stride + 1];
                    }
                }
                break;
            }
            case HostFormat::CF32: {
                float *o = static_cast<float *>(outs[c]) + 2 * hostOffset;
                for (size_t t = 0; t < nTimes; t++) {
                    o[2 * t] = in[t * stride] * kScale16;
                    o[2 * t + 1] = in[t * stride + 1] * kScale16;
                }
                break;
            }
            case HostFormat::CS12: {
                uint8_t *o = static_cast<uint8_t *>(outs[c]);
                for (size_t t = 0; t < nTimes; t++)
                    putSc12(o, hostOffset + t, int16_t(in[t * stride] >> 4), int16_t(in[t * stride + 1] >> 4));
                break;
            }
            }
        } else {
            switch (hf) {
            case HostFormat::CS12: {
                uint8_t *o = static_cast<uint8_t *>(outs[c]);
                if (nChans == 1) {
                    std::memcpy(o + 3 * hostOffset, payload + 3 * wireOffset, 3 * nTimes);
                    break;
                }
                for (size_t t = 0; t < nTimes; t++) {
                    int16_t i, q;
                    getSc12(payload, (wireOffset + t) * nChans + c, i, q);
                    putSc12(o, hostOffset + t, i, q);
                }
                break;
            }
            case HostFormat::CS16: {
                int16_t *o = static_cast<int16_t *>(outs[c]) + 2 * hostOffset;
                for (size_t t = 0; t < nTimes; t++) {
                    int16_t i, q;
                    getSc12(payload, (wireOffset + t) * nChans + c, i, q);
                    o[2 * t] = int16_t(i * 16);
                    o[2 * t + 1] = int16_t(q * 16);
                }
                break;
            }
            case HostFormat::CF32: {
                float *o = static_cast<float *>(outs[c]) + 2 * hostOffset;
                for (size_t t = 0; t < nTimes; t++) {
                    int16_t i, q;
                    getSc12(payload, (wireOffset + t) * nChans + c, i, q);
                    o[2 * t] = i * kScale12;
                    o[2 * t + 1] = q * kScale12;
                }
                break;
            }
            }
        }
    }
}

void pack(const void *const *ins, size_t hostOffset, HostFormat hf, size_t nTimes, uint8_t wf, size_t nChans,
          uint8_t *payload, size_t wireOffset)
{
    for (size_t c = 0; c < nChans; c++) {
        for (size_t t = 0; t < nTimes; t++) {
            int16_t i16 = 0, q16 = 0; // full-scale 16-bit value
            const size_t h = hostOffset + t;
            switch (hf) {
            case HostFormat::CS16: {
                const int16_t *in = static_cast<const int16_t *>(ins[c]);
                i16 = in[2 * h];
                q16 = in[2 * h + 1];
                break;
            }
            case HostFormat::CF32: {
                const float *in = static_cast<const float *>(ins[c]);
                i16 = sat16(in[2 * h] * 32768.0f);
                q16 = sat16(in[2 * h + 1] * 32768.0f);
                break;
            }
            case HostFormat::CS12: {
                int16_t i12, q12;
                getSc12(static_cast<const uint8_t *>(ins[c]), h, i12, q12);
                i16 = int16_t(i12 * 16);
                q16 = int16_t(q12 * 16);
                break;
            }
            }
            const size_t k = (wireOffset + t) * nChans + c;
            if (wf == KC705_FORMAT_SC16) {
                int16_t *o = reinterpret_cast<int16_t *>(payload);
                o[2 * k] = i16;
                o[2 * k + 1] = q16;
            } else {
                // round to 12 bits
                putSc12(payload, k, sat12((i16 + 8) >> 4), sat12((q16 + 8) >> 4));
            }
        }
    }
}

} // namespace kc705
