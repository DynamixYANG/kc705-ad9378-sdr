// orx_drain: drain KC705 ORx C2H at full rate (plain read(), never readv: that takes the XDMA AIO path and hangs),
// and every `every` packets write one record to stdout: 8 x u64 stats + payload (len bytes).
// usage: orx_drain <decim_log2> <pkt_bytes> <every> <rt_prio>
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#define MAGIC 0xC7050001u
enum { XSEL = 0x1004, OCTRL = 0x4004, OOVF = 0x4014, OPKT = 0x4018, ONUML = 0x4024, ONUMH = 0x4028, OSRC = 0x4030, ODEC = 0x4034 };
static volatile uint32_t *R;
static volatile int stop_flag;
static void rw(uint32_t a, uint32_t v) { R[a / 4] = v; }
static uint32_t rr(uint32_t a) { return R[a / 4]; }
static void on_sig(int s) { (void)s; stop_flag = 1; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: %s decim_log2 pkt every rt_prio\n", argv[0]); return 2; }
    int dec = atoi(argv[1]), pkt = atoi(argv[2]), every = atoi(argv[3]), prio = atoi(argv[4]);
    struct sigaction sa = { .sa_handler = on_sig };
    sigaction(SIGTERM, &sa, 0); sigaction(SIGINT, &sa, 0); sigaction(SIGPIPE, &sa, 0);
    int ufd = open("/dev/xdma0_user", O_RDWR | O_SYNC);
    if (ufd < 0) { perror("/dev/xdma0_user"); return 1; }
    R = mmap(0, 0x20000, PROT_READ | PROT_WRITE, MAP_SHARED, ufd, 0);
    rw(OCTRL, 0); usleep(10000);
    rw(XSEL, 1); rw(OSRC, 0); rw(ODEC, dec); rw(OPKT, pkt); rw(ONUML, 0); rw(ONUMH, 0); rw(OCTRL, 2);
    uint32_t ovf0 = rr(OOVF);
    int c2h = open("/dev/xdma0_c2h_0", O_RDONLY);
    if (c2h < 0) { perror("/dev/xdma0_c2h_0"); rw(OCTRL, 0); return 1; }
    if (prio > 0) {
        struct sched_param sp = { .sched_priority = prio };
        if (sched_setscheduler(0, SCHED_FIFO, &sp)) fprintf(stderr, "orx_drain: no SCHED_FIFO permission, normal priority\n");
        else fprintf(stderr, "orx_drain: SCHED_FIFO %d\n", prio);
    }
    // C2H reads are a byte stream (descriptor padding adds filler, a packet may span reads, data left
    // from an earlier stream comes first): frame on the 16-byte-aligned header, like libkc705's PacketFramer.
    const size_t PL = (size_t)pkt + 32, CHUNK = PL + 4096, CAP = 4 * CHUNK;
    uint8_t *buf = aligned_alloc(4096, CAP + 4096);
    size_t have = 0;
    uint64_t pkts = 0, seqerr = 0, disc = 0, skipped = 0, bytes = 0; uint32_t last = 0; int has_last = 0;
    double t0 = now(); uint64_t b0 = 0; double mbps = 0;
    rw(OCTRL, 1);
    while (!stop_flag) {
        // Read exactly what completes the packet at the head of the buffer, so that once in step every
        // read ends on a packet's TLAST (reads that run past TLAST lose the rest of that descriptor).
        size_t need = PL;
        if (have >= 16) {
            uint32_t h0[4]; memcpy(h0, buf, 16);
            if (h0[0] == MAGIC && h0[3] && h0[3] <= (uint32_t)pkt && !(h0[3] & 15) && 32 + h0[3] > have) need = 32 + h0[3] - have;
        }
        if (CAP - have < need) { skipped += have; have = 0; need = PL; }
        ssize_t g = read(c2h, buf + have, need);
        if (g <= 0) { if (g < 0) perror("read"); break; }
        have += g; bytes += g;
        size_t i = 0;
        for (;;) {
            if (have - i < 32) break;
            uint32_t h[4]; memcpy(h, buf + i, 16);
            if (h[0] != MAGIC || h[3] == 0 || h[3] > (uint32_t)pkt || (h[3] & 15)) { i += 16; skipped += 16; continue; }
            if (have - i < 32 + h[3]) break;
            pkts++;
            if (h[1] & (1u << 19)) disc++;
            if (has_last && h[2] != last + 1) seqerr++;
            last = h[2]; has_last = 1;
            if (pkts % every == 0) {
                double t = now();
                if (t - t0 > 0.5) { mbps = (bytes - b0) / (t - t0) / 1e6; t0 = t; b0 = bytes; }
                uint64_t rec[8] = { pkts, seqerr, disc, skipped, (uint64_t)(rr(OOVF) - ovf0), (uint64_t)(mbps * 1000), h[3], 0 };
                if (fwrite(rec, sizeof rec, 1, stdout) != 1 || fwrite(buf + i + 32, h[3], 1, stdout) != 1) { stop_flag = 1; break; }
                fflush(stdout);
            }
            i += 32 + h[3];
        }
        memmove(buf, buf + i, have - i); have -= i;
    }
    uint64_t bad = skipped;
    rw(OCTRL, 0);
    close(c2h);
    fprintf(stderr, "orx_drain: stopped, %llu packets, seq err %llu, DISCONT %llu, bad %llu, FPGA overflows %u\n",
            (unsigned long long)pkts, (unsigned long long)seqerr, (unsigned long long)disc, (unsigned long long)bad, rr(OOVF) - ovf0);
    return 0;
}
