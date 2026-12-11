#include "kc705/Link.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "kc705/kc705_regmap.h"

namespace kc705 {

namespace {

std::string readLine(const std::string &path)
{
    std::ifstream f(path);
    std::string s;
    if (f) std::getline(f, s);
    return s;
}

// UDP data packet: 32-byte kc705 header + payload; per frame on the wire add Ethernet (14) + FCS (4) +
// preamble/SFD (8) + inter-frame gap (12) + IPv4 (20) + UDP (8).
double udpEfficiency(double payload) { return payload / (payload + KC705_PKT_HDR_BYTES + 66.0); }

// interface whose route covers `ip` (longest prefix), from /proc/net/route
std::string routeInterface(const std::string &ip)
{
    in_addr a{};
    if (::inet_pton(AF_INET, ip.c_str(), &a) != 1) return "";
    std::ifstream f("/proc/net/route");
    std::string line, best;
    int bestLen = -1;
    std::getline(f, line); // header
    while (std::getline(f, line)) {
        std::istringstream ss(line);
        std::string ifn;
        unsigned dest = 0, gw = 0, flags = 0, refcnt = 0, use = 0, metric = 0, mask = 0;
        ss >> ifn >> std::hex >> dest >> gw >> flags >> std::dec >> refcnt >> use >> metric >> std::hex >> mask;
        if (!ss) continue;
        if ((a.s_addr & mask) != (dest & mask)) continue; // both in network byte order as stored
        int len = __builtin_popcount(mask);
        if (len > bestLen) {
            bestLen = len;
            best = ifn;
        }
    }
    return best;
}

} // namespace

LinkInfo pcieLink(unsigned gen, unsigned width, bool detected)
{
    LinkInfo l;
    l.kind = "pcie";
    l.detected = detected;
    l.pcieGen = gen;
    l.pcieWidth = width;
    // Gen1 2.5 GT/s, Gen2 5 GT/s, both 8b/10b: 250 / 500 MB/s per lane and direction
    const double lane = gen >= 2 ? 500e6 : 250e6;
    l.h2cBytesPerSec = l.c2hBytesPerSec = lane * width * kPcieEfficiency;
    char b[64];
    std::snprintf(b, sizeof(b), "PCIe Gen%u x%u%s", gen, width, detected ? "" : " (assumed)");
    l.desc = b;
    return l;
}

LinkInfo sfpLink(unsigned mbps, bool detected)
{
    LinkInfo l;
    l.kind = "sfp";
    l.detected = detected;
    l.ethMbps = std::min(mbps, 10000u); // the FPGA side is 10GBASE-R
    l.h2cBytesPerSec = l.c2hBytesPerSec = l.ethMbps * 1e6 / 8.0 * udpEfficiency(8192.0);
    char b[64];
    std::snprintf(b, sizeof(b), "10GbE, host NIC %u Mb/s%s", mbps, detected ? "" : " (assumed)");
    l.desc = b;
    return l;
}

LinkInfo detectLink(const Transport &t, const Args &args)
{
    const std::string ov = argOr(args, "link", "");
    if (!ov.empty()) {
        unsigned a = 0, b = 0;
        if (std::sscanf(ov.c_str(), "pcie:%u:%u", &a, &b) == 2 && a >= 1 && a <= 2 && b >= 1 && b <= 8) {
            LinkInfo l = pcieLink(a, b, false);
            l.desc = l.desc.substr(0, l.desc.find(" (")) + " (set by link=)";
            return l;
        }
        if (std::sscanf(ov.c_str(), "sfp:%u", &a) == 1 && a > 0) {
            LinkInfo l = sfpLink(a, false);
            l.desc = l.desc.substr(0, l.desc.find(" (")) + " (set by link=)";
            return l;
        }
        throw Error("link= must be pcie:<gen>:<width> or sfp:<Mb/s>, got '" + ov + "'");
    }
    if (t.transportId() == KC705_TRANSPORT_SFP) {
        if (t.kind() == "sfp") {
            const std::string ifn = routeInterface(t.address());
            const std::string sp = ifn.empty() ? "" : readLine("/sys/class/net/" + ifn + "/speed");
            const long mbps = sp.empty() ? -1 : std::strtol(sp.c_str(), nullptr, 10);
            if (mbps > 0) {
                LinkInfo l = sfpLink(unsigned(mbps), true);
                l.desc += " (" + ifn + ")";
                return l;
            }
        }
        return sfpLink(10000, false);
    }
    if (t.kind() == "pcie") {
        // address() is the XDMA prefix, e.g. /dev/xdma0
        std::string name = t.address();
        name = name.substr(name.find_last_of('/') + 1);
        const std::string base = "/sys/class/xdma/" + name + "_user/device/";
        const std::string sp = readLine(base + "current_link_speed"), w = readLine(base + "current_link_width");
        if (!sp.empty() && !w.empty()) {
            const double gts = std::strtod(sp.c_str(), nullptr);
            return pcieLink(gts >= 5.0 ? 2u : 1u, unsigned(std::strtoul(w.c_str(), nullptr, 10)), true);
        }
    }
    return pcieLink(2, 8, false); // KC705 maximum
}

double wireBytesPerSample(uint8_t wireFormat) { return wireFormat == KC705_FORMAT_SC12 ? 3.0 : 4.0; }

double streamBytesPerSec(double sampleRate, size_t chans, uint8_t wireFormat)
{
    return sampleRate * double(chans) * wireBytesPerSample(wireFormat);
}

double maxStreamRate(const LinkInfo &l, bool tx, double profileRate, size_t chans, uint8_t wireFormat, unsigned maxLog2)
{
    for (unsigned n = 0; n <= maxLog2; n++) {
        const double r = profileRate / double(1u << n);
        if (streamBytesPerSec(r, chans, wireFormat) <= (tx ? l.h2cBytesPerSec : l.c2hBytesPerSec)) return r;
    }
    return 0;
}

std::string checkStreamFits(const LinkInfo &l, bool tx, double hostRate, size_t chans, uint8_t wireFormat,
                            double profileRate)
{
    const double need = streamBytesPerSec(hostRate, chans, wireFormat);
    const double have = tx ? l.h2cBytesPerSec : l.c2hBytesPerSec;
    if (need <= have) return "";
    std::string hint;
    const double fit = profileRate > 0 ? maxStreamRate(l, tx, profileRate, chans, KC705_FORMAT_SC16) : 0;
    if (fit > 0) {
        char h[160];
        std::snprintf(h, sizeof(h), "Set the sample rate to %.2f MSPS (FPGA %s by %u)", fit / 1e6,
                      tx ? "interpolation" : "decimation", unsigned(std::lround(profileRate / fit)));
        hint = h;
    } else {
        hint = "Lower the sample rate";
    }
    char b[400];
    std::snprintf(b, sizeof(b),
                  "%s stream of %zu x %.2f MSPS %s needs %.2f GB/s but %s carries %.2f GB/s per direction. "
                  "%s, use fewer channels, or DDR3 burst mode (not limited by the link).",
                  tx ? "Tx" : "ORx", chans, hostRate / 1e6, wireFormat == KC705_FORMAT_SC12 ? "sc12" : "sc16",
                  need / 1e9, l.desc.c_str(), have / 1e9, hint.c_str());
    return b;
}

bool streamsFit(const LinkInfo &l, double sampleRate, unsigned nTx, unsigned nOrx, uint8_t wireFormat)
{
    return streamBytesPerSec(sampleRate, nTx, wireFormat) <= l.h2cBytesPerSec &&
           streamBytesPerSec(sampleRate, nOrx, wireFormat) <= l.c2hBytesPerSec;
}

} // namespace kc705
