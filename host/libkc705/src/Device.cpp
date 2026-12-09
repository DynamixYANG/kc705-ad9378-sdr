#include "kc705/Device.hpp"

#include <chrono>
#include <cstdio>
#include <thread>

#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

namespace kc705 {

std::string DeviceInfo::fpgaVersionString() const
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u (%08x)", fpgaVersion >> 24, (fpgaVersion >> 16) & 0xFF,
                  fpgaVersion & 0xFFFF, gitHash);
    return buf;
}

Device::Device(const Args &args) : t_(makeTransport(args)) { open(args); }

Device::Device(std::unique_ptr<Transport> t, const Args &args) : t_(std::move(t)) { open(args); }

Device::~Device() = default;

void Device::open(const Args &args)
{
    Transport &t = *t_;
    info_.deviceId = t.read32(KC705_SYS_DEVICE_ID);
    if (info_.deviceId != KC705_DEVICE_ID) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "not a KC705 SDR image at %s (DEVICE_ID 0x%08x)", t.address().c_str(), info_.deviceId);
        throw Error(buf);
    }
    info_.protoVersion = t.read32(KC705_SYS_PROTO_VERSION);
    if ((info_.protoVersion >> 16) != (KC705_PROTO_VERSION >> 16)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "FPGA protocol version %u.%u, driver needs %u.x: update the FPGA image or the driver",
                      info_.protoVersion >> 16, info_.protoVersion & 0xFFFF, KC705_PROTO_VERSION >> 16);
        throw Error(buf);
    }
    info_.fpgaVersion = t.read32(KC705_SYS_FPGA_VERSION);
    info_.gitHash = t.read32(KC705_SYS_GIT_HASH);
    info_.buildTime = t.read32(KC705_SYS_BUILD_TIME);
    info_.caps = t.read32(KC705_SYS_CAPS);
    info_.dna = uint64_t(t.read32(KC705_SYS_DNA_LO)) | (uint64_t(t.read32(KC705_SYS_DNA_HI)) << 32);
    char ser[32];
    std::snprintf(ser, sizeof(ser), "%014llx", (unsigned long long)info_.dna);
    info_.serial = ser;
    info_.transport = t.kind();
    info_.address = t.address();

    // Claim the data path. Refuse if the other transport is streaming.
    const uint32_t st = t.read32(KC705_XPORT_STATUS);
    const uint32_t active = (st & KC705_XPORT_STATUS_ACTIVE_MASK) >> KC705_XPORT_STATUS_ACTIVE_SHIFT;
    if ((st & KC705_XPORT_STATUS_BUSY_MASK) && active != t.transportId() && argInt(args, "force", 0) == 0)
        throw Error("the data path is busy on the other transport; stop that stream first (or pass force=1)");
    t.write32(KC705_XPORT_SEL, t.transportId());

    rpc_ = std::make_unique<RpcClient>(t);
}

std::vector<Args> Device::find(const Args &hint)
{
    std::vector<Args> out;
    const std::string tr = argOr(hint, "transport", "auto");
    if (tr == "mock") {
        Args a;
        a["transport"] = "mock";
        a["serial"] = "00000000c705c705";
        a["label"] = "KC705 AD9378 (mock)";
        out.push_back(a);
        return out;
    }
    if (tr == "auto" || tr == "pcie") {
        for (auto &a : discoverPcie(hint)) out.push_back(a);
    }
    if (tr == "auto" || tr == "sfp") {
        for (auto &a : discoverUdp(hint)) out.push_back(a);
    }
    return out;
}

void Device::waitRadioReady(double timeoutS, bool autoInit, const std::string &profile)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutS);
    bool started = false;
    for (;;) {
        RadioStatus s = rpc_->status();
        if (s.ready) return;
        if (s.errCode)
            throw Error("radio bring-up failed at step " + stepName(s.errStep) + ", error code " + std::to_string(s.errCode) +
                        " (see kc705ctl status)");
        if (s.step == KC705_STEP_NONE && autoInit && !started) {
            try {
                std::vector<uint32_t> a;
                RpcClient::putStr(a, profile);
                rpc_->call(KC705_OP_INIT, a);
                started = true;
            } catch (const RpcError &e) {
                if (e.status != KC705_RPC_ST_BUSY) throw;
            }
        }
        if (std::chrono::steady_clock::now() > deadline)
            throw Error("radio not ready (step " + stepName(s.step) + ") after " + std::to_string(timeoutS) + " s");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

double Device::sampleRate() { return double(t_->read32(KC705_SYS_SAMPLE_RATE)); }

uint64_t Device::timeNow() { return read64(*t_, KC705_TIME_NOW_LO); }

void Device::setTime(uint64_t ticks, bool atNextPps)
{
    write64(*t_, KC705_TIME_SET_LO, ticks);
    t_->write32(KC705_TIME_CTRL, atNextPps ? KC705_TIME_CTRL_SET_NEXT_PPS_MASK : KC705_TIME_CTRL_SET_NOW_MASK);
}

uint64_t Device::lastPpsTime() { return read64(*t_, KC705_TIME_PPS_LAST_LO); }

std::unique_ptr<RxStream> Device::makeRx(const std::vector<size_t> &chans, HostFormat hf, uint8_t wf, uint32_t payloadBytes)
{
    if (wf == KC705_FORMAT_SC12 && !hasCap(KC705_SYS_CAPS_SC12_MASK)) throw Error("this FPGA image has no sc12 support");
    size_t numOrx = (info_.caps & KC705_SYS_CAPS_NUM_ORX_MASK) >> KC705_SYS_CAPS_NUM_ORX_SHIFT;
    if (numOrx < 1) numOrx = 1;
    for (size_t c : chans)
        if (c >= numOrx)
            throw Error("ORx channel " + std::to_string(c) + " out of range: the image has " + std::to_string(numOrx) +
                        " ORx stream(s) (AD9378-2: one ORx path, pick ORx1/ORx2 with orxSelect)");
    return std::make_unique<RxStream>(*t_, chans, hf, wf, payloadBytes);
}

void Device::setRateLog2(unsigned txLog2, unsigned orxLog2)
{
    if (txLog2 > 3 || orxLog2 > 3) throw Error("rate conversion factor must be 1, 2, 4 or 8");
    if ((txLog2 || orxLog2) && !hasResampler()) throw Error("this FPGA image has no rate conversion (SYS.CAPS.RESAMP)");
    t_->write32(KC705_TX_INTERP, txLog2);
    t_->write32(KC705_ORX_DECIM, orxLog2);
}

unsigned Device::txRateLog2() { return t_->read32(KC705_TX_INTERP) & 3; }
unsigned Device::orxRateLog2() { return t_->read32(KC705_ORX_DECIM) & 3; }

std::unique_ptr<TxStream> Device::makeTx(const std::vector<size_t> &chans, HostFormat hf, uint8_t wf)
{
    if (wf == KC705_FORMAT_SC12 && !hasCap(KC705_SYS_CAPS_SC12_MASK)) throw Error("this FPGA image has no sc12 support");
    return std::make_unique<TxStream>(*t_, chans, hf, wf);
}

} // namespace kc705
