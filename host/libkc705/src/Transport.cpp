#include "kc705/Transport.hpp"

#include <cstdlib>

namespace kc705 {

std::string argOr(const Args &a, const std::string &key, const std::string &def)
{
    auto it = a.find(key);
    return it == a.end() || it->second.empty() ? def : it->second;
}

long long argInt(const Args &a, const std::string &key, long long def)
{
    auto it = a.find(key);
    if (it == a.end() || it->second.empty()) return def;
    return std::strtoll(it->second.c_str(), nullptr, 0);
}

double argDouble(const Args &a, const std::string &key, double def)
{
    auto it = a.find(key);
    if (it == a.end() || it->second.empty()) return def;
    return std::strtod(it->second.c_str(), nullptr);
}

void Transport::readBlock(uint32_t addr, uint32_t *out, size_t words)
{
    for (size_t i = 0; i < words; i++) out[i] = read32(addr + uint32_t(4 * i));
}

void Transport::writeBlock(uint32_t addr, const uint32_t *in, size_t words)
{
    for (size_t i = 0; i < words; i++) write32(addr + uint32_t(4 * i), in[i]);
}

uint64_t read64(Transport &t, uint32_t lo)
{
    uint32_t l = t.read32(lo); // latches HI
    uint32_t h = t.read32(lo + 4);
    return uint64_t(l) | (uint64_t(h) << 32);
}

void write64(Transport &t, uint32_t lo, uint64_t v)
{
    t.write32(lo + 4, uint32_t(v >> 32));
    t.write32(lo, uint32_t(v)); // commits
}

std::unique_ptr<Transport> makeTransport(const Args &args)
{
    const std::string tr = argOr(args, "transport", "auto");
    if (tr == "pcie") return makePcieTransport(args);
    if (tr == "sfp" || tr == "udp") return makeUdpTransport(args);
    if (tr == "mock") return makeMockTransport(args);
    if (tr != "auto") throw Error("unknown transport '" + tr + "' (pcie, sfp, mock, auto)");
    if (args.count("addr")) return makeUdpTransport(args);
    auto pcie = discoverPcie(args);
    if (!pcie.empty()) return makePcieTransport(pcie.front());
    auto udp = discoverUdp(args);
    if (!udp.empty()) return makeUdpTransport(udp.front());
    throw Error("no KC705 found on PCIe or SFP (give transport=pcie|sfp and dev=/addr=)");
}

} // namespace kc705
