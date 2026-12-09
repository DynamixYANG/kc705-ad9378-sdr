// kc705-sim: pretends to be a KC705 on the network (10GbE/UDP side), backed by the DeviceModel.
// Usage: kc705-sim [--bind=127.0.0.1] [--ctrl_port=49705] [--data_port=49706] [--realtime=1] [--speed=1]
//                  [--profile=sim_1m92] [--noise_dbfs=-60] [--tone_dbfs=-20] [--tone_hz=2400250000] [--verbose=1]
// Then: SoapySDRUtil --find="driver=kc705,transport=sfp,addr=127.0.0.1"   or   kc705ctl --addr 127.0.0.1 status
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#include "DeviceModel.hpp"
#include "MockTransport.hpp"
#include "kc705/kc705_packet.h"
#include "kc705/kc705_regmap.h"

using namespace kc705;

static std::atomic<bool> g_stop{false};
static void onSignal(int) { g_stop = true; }

static int bindUdp(const std::string &ip, uint16_t port)
{
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    int buf = 16 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof(buf));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    ::inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
    if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) < 0) {
        std::perror(("bind " + ip + ":" + std::to_string(port)).c_str());
        std::exit(1);
    }
    return fd;
}

static bool readable(int fd, int ms)
{
    pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, ms) > 0;
}

int main(int argc, char **argv)
{
    Args args;
    for (int i = 1; i < argc; i++) {
        std::string s = argv[i];
        if (s == "-h" || s == "--help") {
            std::cout << "kc705-sim [--bind=IP] [--ctrl_port=N] [--data_port=N] [--realtime=1] [--speed=1] [--profile=NAME]\n"
                         "          [--num_orx=1]\n"
                         "          [--noise_dbfs=-60] [--tone_dbfs=-20] [--tone_hz=HZ] [--verbose=1]\n";
            return 0;
        }
        if (s.rfind("--", 0) == 0) s = s.substr(2);
        auto eq = s.find('=');
        if (eq == std::string::npos) args[s] = "1";
        else args[s.substr(0, eq)] = s.substr(eq + 1);
    }
    const std::string bindIp = argOr(args, "bind", "127.0.0.1");
    const uint16_t ctrlPort = uint16_t(argInt(args, "ctrl_port", KC705_UDP_CTRL_PORT));
    const uint16_t dataPort = uint16_t(argInt(args, "data_port", KC705_UDP_DATA_PORT));
    const bool verbose = argInt(args, "verbose", 0) != 0;
    if (!args.count("realtime")) args["realtime"] = "1";

    auto model = std::make_shared<sim::DeviceModel>(mockOptionsFromArgs(args));
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const int ctl = bindUdp(bindIp, ctrlPort);
    const int data = bindUdp(bindIp, dataPort);
    const int out = bindUdp(bindIp, 0); // ORx data and Tx credits leave from here

    auto hostAddr = [&](uint32_t portReg) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(model->read32(KC705_XPORT_HOST_IP));
        a.sin_port = htons(uint16_t(model->read32(portReg)));
        return a;
    };

    std::printf("kc705-sim: control %s:%u data %u, sample rate %.0f Hz, %s\n", bindIp.c_str(), ctrlPort, dataPort,
                model->sampleRate(), argInt(args, "realtime", 1) ? "real time" : "free running");
    std::fflush(stdout);

    // control: register access + discovery
    std::thread ctlThread([&] {
        constexpr uint32_t kMagic = 0x4B43544C;
        std::vector<uint8_t> req(4 * 300), resp(4 * 300);
        while (!g_stop) {
            if (!readable(ctl, 100)) continue;
            sockaddr_in from{};
            socklen_t flen = sizeof(from);
            ssize_t n = ::recvfrom(ctl, req.data(), req.size(), 0, reinterpret_cast<sockaddr *>(&from), &flen);
            if (n < 20 || kc705_get32(req.data()) != kMagic) continue;
            const uint32_t w1 = kc705_get32(req.data() + 4);
            const uint8_t op = uint8_t(w1 & 0x7F);
            const uint32_t addr = kc705_get32(req.data() + 8);
            uint32_t count = kc705_get32(req.data() + 12);
            uint32_t status = 0;
            size_t rlen = 20;
            if (count > 256) {
                status = 1;
                count = 0;
            }
            switch (op) {
            case 1: // READ
                for (uint32_t i = 0; i < count; i++) kc705_put32(resp.data() + 20 + 4 * i, model->read32(addr + 4 * i));
                rlen += 4 * count;
                break;
            case 2: // WRITE
                if (size_t(n) < 20 + 4 * size_t(count)) {
                    status = 2;
                    break;
                }
                for (uint32_t i = 0; i < count; i++) model->write32(addr + 4 * i, kc705_get32(req.data() + 20 + 4 * i));
                break;
            case 3: { // DISCOVER
                const uint32_t regsToSend[] = {KC705_SYS_DEVICE_ID, KC705_SYS_FPGA_VERSION, KC705_SYS_PROTO_VERSION,
                                               KC705_SYS_DNA_LO,    KC705_SYS_DNA_HI,       KC705_SYS_CAPS,
                                               KC705_XPORT_SEL};
                count = 7;
                for (uint32_t i = 0; i < count; i++) kc705_put32(resp.data() + 20 + 4 * i, model->read32(regsToSend[i]));
                rlen += 4 * count;
                break;
            }
            default: status = 2; break;
            }
            kc705_put32(resp.data(), kMagic);
            kc705_put32(resp.data() + 4, w1 | 0x80);
            kc705_put32(resp.data() + 8, addr);
            kc705_put32(resp.data() + 12, count);
            kc705_put32(resp.data() + 16, status);
            ::sendto(ctl, resp.data(), rlen, 0, reinterpret_cast<sockaddr *>(&from), flen);
            if (verbose) std::printf("ctl op %u addr 0x%08x count %u\n", op, addr, count);
        }
    });

    // Tx data in, credits out
    std::thread txThread([&] {
        std::vector<uint8_t> pkt(16384);
        while (!g_stop) {
            if (!readable(data, 100)) continue;
            ssize_t n = ::recv(data, pkt.data(), pkt.size(), 0);
            if (n <= 0) continue;
            model->consumeTx(pkt.data(), size_t(n));
            kc705_pkt_hdr_t h;
            if (model->creditDue(h)) {
                uint8_t c[KC705_PKT_HDR_BYTES];
                kc705_pkt_encode(c, &h);
                sockaddr_in dst = hostAddr(KC705_XPORT_HOST_TX_PORT);
                ::sendto(out, c, sizeof(c), 0, reinterpret_cast<sockaddr *>(&dst), sizeof(dst));
            }
        }
    });

    // ORx data out
    std::thread rxThread([&] {
        std::vector<uint8_t> pkt(KC705_PKT_HDR_BYTES + 9000);
        while (!g_stop) {
            if (model->transportSel() != KC705_TRANSPORT_SFP) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            uint32_t payload = model->read32(KC705_XPORT_UDP_PAYLOAD);
            size_t n = model->produceOrx(pkt.data(), pkt.size(), payload, 20000);
            if (!n) continue;
            sockaddr_in dst = hostAddr(KC705_XPORT_HOST_RX_PORT);
            if (dst.sin_port == 0) continue;
            ::sendto(out, pkt.data(), n, 0, reinterpret_cast<sockaddr *>(&dst), sizeof(dst));
        }
    });

    while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ctlThread.join();
    txThread.join();
    rxThread.join();
    ::close(ctl);
    ::close(data);
    ::close(out);
    return 0;
}
