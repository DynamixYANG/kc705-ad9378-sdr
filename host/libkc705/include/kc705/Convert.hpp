// Sample format conversion between the wire (sc16 / sc12, channel-interleaved) and host buffers (one per channel).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace kc705 {

enum class HostFormat { CF32, CS16, CS12 };

HostFormat parseHostFormat(const std::string &soapyName); // "CF32", "CS16", "CS12"; throws otherwise
size_t hostBytesPerSample(HostFormat f);                   // per complex sample
std::string hostFormatName(HostFormat f);

// Bytes on the wire for nTimes sample times with nChans channels. nTimes must keep sc12 whole (multiple of 4 samples total).
size_t wireBytes(uint8_t wireFormat, size_t nChans, size_t nTimes);
// Sample times that fit in `bytes` of payload.
size_t wireTimes(uint8_t wireFormat, size_t nChans, size_t bytes);
// Smallest number of sample times whose wire size is a multiple of the payload alignment.
size_t wireTimeQuantum(uint8_t wireFormat, size_t nChans);

// wire -> host. Reads nTimes sample times starting at sample time `wireOffset` of the payload,
// writes to outs[c] starting at element `hostOffset`.
void unpack(const uint8_t *payload, uint8_t wireFormat, size_t nChans, size_t wireOffset, size_t nTimes,
            HostFormat hf, void *const *outs, size_t hostOffset);

// host -> wire. Writes nTimes sample times at sample time `wireOffset` of the payload.
void pack(const void *const *ins, size_t hostOffset, HostFormat hf, size_t nTimes, uint8_t wireFormat, size_t nChans,
          uint8_t *payload, size_t wireOffset);

} // namespace kc705
