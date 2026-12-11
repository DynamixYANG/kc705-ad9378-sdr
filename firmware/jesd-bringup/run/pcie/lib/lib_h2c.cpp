// lib_h2c <interp_log2> <seconds> [tx_inflight]: x2-style Tx stream through libkc705's PCIe TxLink (zero sc16, Tx1 only).
#include <kc705/Transport.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using namespace kc705;
int main(int c, char **v)
{
    int lg = atoi(v[1]); double secs = atof(v[2]);
    Args a{{"dev", "/dev/xdma0"}};
    for (int i = 3; i < c; i++) { std::string s = v[i]; auto e = s.find('='); if (e == std::string::npos) a["tx_inflight"] = s; else a[s.substr(0, e)] = s.substr(e + 1); }
    auto t = makePcieTransport(a);
    auto R = [&](uint32_t x) { return t->read32(x); };
    t->write32(0x3004, 0); t->write32(0x1004, 1); t->write32(0x3008, 1); t->write32(0x300C, 0);
    t->write32(0x3030, lg); t->write32(0x3004, 2);
    t->write32(0x3014, 0xffffffff); t->write32(0x3018, 0xffffffff); t->write32(0x3020, 0xffffffff); // write-to-clear
    uint32_t u0 = R(0x3014), e0 = R(0x301C);
    StreamConfig cfg; cfg.chanMask = 1;
    double tot = 0; long n = 0; double dt;
    {
        auto tx = t->openTx(cfg);
        size_t pl = tx->maxPayload();
        std::vector<uint8_t> b(32 + pl, 0); uint32_t *w = (uint32_t *)b.data();
        t->write32(0x3004, 1);
        auto t0 = std::chrono::steady_clock::now(); bool last = false;
        while (!last) {
            last = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= secs;
            w[0] = 0xC7050001u; w[1] = 1u | (1u << 4) | (n == 0 ? 1u << 16 : 0) | (last ? 1u << 17 : 0); w[2] = uint32_t(n); w[3] = uint32_t(pl);
            while (!tx->send(b.data(), b.size(), 1000000)) {}
            n++; tot += b.size();
        }
        dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        printf("libkc705 H2C: %ld packets x %zu B payload, %.1f MB/s over %.2f s\n", n, pl, tot / dt / 1e6, dt);
    } // TxLink dtor drains queued writes
    usleep(200000);
    printf("UNDERFLOWS %u (start %u)  LATE %u  SEQ_ERRS %u  EOB_ACKS +%u  FIFO_LEVEL %u\n", R(0x3014), u0, R(0x3018), R(0x3020), R(0x301C) - e0, R(0x3024));
    t->write32(0x3004, 0);
}
