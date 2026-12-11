// Host link capacity (PCIe negotiated generation / width, or SFP Ethernet speed) and the check whether a
// continuous stream fits it. DDR3 burst playback / capture does not use the host link while it runs, so it
// is not limited by this.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "kc705/Transport.hpp"

namespace kc705 {

struct LinkInfo {
    std::string kind;      // "pcie" or "sfp"
    std::string desc;      // e.g. "PCIe Gen2 x8", "10GbE (NIC 10000 Mb/s)"
    bool detected = false; // false: read from the arg override or assumed (KC705 maximum)
    unsigned pcieGen = 0, pcieWidth = 0;
    unsigned ethMbps = 0;
    double h2cBytesPerSec = 0; // host -> FPGA (Tx samples), payload bytes after protocol overhead
    double c2hBytesPerSec = 0; // FPGA -> host (ORx samples)
};

// Usable fraction of the raw PCIe rate for XDMA streaming (TLP / DLLP overhead, 128-256 B payloads).
constexpr double kPcieEfficiency = 0.80;

// Arg `link` overrides detection: "pcie:<gen>:<width>" (e.g. pcie:2:4) or "sfp:<Mb/s>" (e.g. sfp:10000).
// PCIe: /sys/class/xdma/<dev>_user/device/current_link_{speed,width}. SFP: speed of the host interface that
// routes to the FPGA IP (/proc/net/route, /sys/class/net/<if>/speed), capped at 10 Gb/s.
LinkInfo detectLink(const Transport &t, const Args &args);
LinkInfo pcieLink(unsigned gen, unsigned width, bool detected);
LinkInfo sfpLink(unsigned mbps, bool detected);

// Bytes per complex sample on the wire: sc16 = 4, sc12 = 3.
double wireBytesPerSample(uint8_t wireFormat);
double streamBytesPerSec(double sampleRate, size_t chans, uint8_t wireFormat);

// Fit of a continuous stream at hostRate. Returns "" when it fits, otherwise a message for the user. With
// profileRate > 0 the message names the highest FPGA-resampled rate (profileRate / 2^n, n <= 3) that fits in sc16.
std::string checkStreamFits(const LinkInfo &l, bool tx, double hostRate, size_t chans, uint8_t wireFormat,
                            double profileRate = 0);

// Highest profileRate / 2^n (n = 0..maxLog2) that carries `chans` streams in wireFormat; 0 if none.
double maxStreamRate(const LinkInfo &l, bool tx, double profileRate, size_t chans, uint8_t wireFormat, unsigned maxLog2 = 3);

// Continuous streaming of nTx Tx channels and nOrx ORx paths at sampleRate in wireFormat fits both directions.
bool streamsFit(const LinkInfo &l, double sampleRate, unsigned nTx, unsigned nOrx, uint8_t wireFormat);

} // namespace kc705
