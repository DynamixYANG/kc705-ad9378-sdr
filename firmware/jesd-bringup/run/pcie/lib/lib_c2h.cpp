// lib_c2h <src> <decim_log2> <seconds> [key=val ...]: ORx stream through libkc705's PCIe RxLink, report rate,
// seq gaps, DISCONT, and the FPGA overflow / high-water-mark registers.
#include <kc705/Transport.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
using namespace kc705;
int main(int c, char **v)
{
    int src = atoi(v[1]), lg = atoi(v[2]); double secs = atof(v[3]);
    Args a{{"dev", "/dev/xdma0"}};
    for (int i = 4; i < c; i++) { std::string s = v[i]; auto e = s.find('='); a[s.substr(0, e)] = s.substr(e + 1); }
    auto t = makePcieTransport(a);
    auto R = [&](uint32_t x) { return t->read32(x); };
    t->write32(0x4004, 0); t->write32(0x1004, 1); t->write32(0x4008, 1); t->write32(0x400C, 0);
    t->write32(0x4030, src); t->write32(0x4034, lg); t->write32(0x4024, 0); t->write32(0x4028, 0);
    t->write32(0x4004, 2);
    for (uint32_t r : {0x4014u, 0x4038u, 0x403Cu, 0x1050u}) t->write32(r, 0xffffffff); // write-to-clear
    StreamConfig cfg; cfg.chanMask = 1;
    long pk = 0, gaps = 0, disc = 0; double bytes = 0; uint32_t last = 0; bool first = true;
    double dt;
    {
        auto rx = t->openRx(cfg);
        std::vector<uint8_t> b(rx->maxPacket());
        t->write32(0x4004, 1);
        auto t0 = std::chrono::steady_clock::now(); auto ts = t0; bool started = false;
        while (true) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration<double>(now - t0).count() > secs + 0.5) break;
            size_t n = rx->recv(b.data(), b.size(), 200000);
            if (!n) continue;
            uint32_t *w = (uint32_t *)b.data();
            if (!started && std::chrono::duration<double>(now - t0).count() > 0.5) { started = true; ts = now; pk = 0; bytes = 0; gaps = 0; disc = 0; }
            if (!first && w[2] != last + 1) gaps++;
            if (w[1] & (1u << 19)) disc++;
            first = false; last = w[2]; pk++; bytes += n;
        }
        dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - ts).count();
        t->write32(0x4004, 0);
    }
    double need = 491.52e6 * 4 / (1 << lg);
    printf("src %d /%d: %.1f MB/s (need %.1f), %ld pkts, seq gaps %ld, DISCONT %ld | OVERFLOWS %u LOST_SAMPS %u FIFO_HWM %u/524288 C2H_HWM %u STATUS 0x%x\n",
           src, 1 << lg, bytes / dt / 1e6, need / 1e6, pk, gaps, disc, R(0x4014), R(0x4038), R(0x403C), R(0x1050), R(0x4010));
}
