// DDR3 burst mode: upload a Tx waveform, play it at a trigger time while capturing ORx into DDR3, read the capture back.
#pragma once

#include <cstdint>
#include <vector>

#include "kc705/Convert.hpp"
#include "kc705/Transport.hpp"
#include "kc705/kc705_regmap.h"

namespace kc705 {

struct BurstArm {
    bool play = true;
    bool capture = true;
    bool immediate = false;   // ignore trigTicks, start now
    uint64_t trigTicks = 0;   // sample count at which Tx playback and ORx capture start together
    uint32_t repeat = 1;      // Tx playbacks, 0 = loop until abort
    size_t captureTimes = 0;  // ORx samples per channel
    std::vector<size_t> captureChans{0, 1};
    uint8_t captureFormat = KC705_FORMAT_SC16;
};

class BurstManager {
public:
    explicit BurstManager(Transport &t) : t_(t) {}

    // Upload nTimes samples per channel into the Tx region. Returns bytes stored.
    size_t load(const std::vector<size_t> &chans, HostFormat hf, const void *const *buffs, size_t nTimes,
                uint8_t wireFormat = KC705_FORMAT_SC16);
    void arm(const BurstArm &cfg);
    void abort();
    uint32_t status();
    bool waitDone(double timeoutS);
    // Read the ORx capture region. Returns samples per channel; firstTicks = trigger time.
    size_t readback(HostFormat hf, void *const *buffs, size_t maxTimes, uint64_t &firstTicks, double timeoutS = 5.0);

private:
    Transport &t_;
    std::vector<size_t> capChans_;
    uint8_t capFmt_ = KC705_FORMAT_SC16;
    size_t capTimes_ = 0;
};

} // namespace kc705
