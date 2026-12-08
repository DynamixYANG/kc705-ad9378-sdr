// High-level device handle shared by the SoapySDR driver, a future UHD driver and tools.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "kc705/RpcClient.hpp"
#include "kc705/Stream.hpp"
#include "kc705/Transport.hpp"

namespace kc705 {

struct DeviceInfo {
    uint32_t deviceId = 0, fpgaVersion = 0, gitHash = 0, buildTime = 0, protoVersion = 0, caps = 0;
    uint64_t dna = 0;
    std::string serial;    // hex of device DNA
    std::string transport; // pcie / sfp / mock
    std::string address;
    std::string fpgaVersionString() const;
};

class Device {
public:
    // Opens the transport, checks DEVICE_ID / PROTO_VERSION and claims the data path (XPORT.SEL).
    explicit Device(const Args &args);
    explicit Device(std::unique_ptr<Transport> t, const Args &args = {});
    ~Device();

    static std::vector<Args> find(const Args &hint);

    Transport &transport() { return *t_; }
    RpcClient &rpc() { return *rpc_; }
    const DeviceInfo &info() const { return info_; }
    bool hasCap(uint32_t mask) const { return (info_.caps & mask) != 0; }

    // Wait until kc705-cfgd reports the radio ready (it brings the radio up by itself at power-on).
    // If it is idle (step 0) and autoInit, start INIT with `profile`.
    void waitRadioReady(double timeoutS, bool autoInit, const std::string &profile = "");

    double sampleRate();                 // SYS.SAMPLE_RATE
    uint64_t timeNow();                  // TIME.NOW
    void setTime(uint64_t ticks, bool atNextPps);
    uint64_t lastPpsTime();

    std::unique_ptr<RxStream> makeRx(const std::vector<size_t> &chans, HostFormat hf, uint8_t wireFormat, uint32_t payloadBytes = 0);
    std::unique_ptr<TxStream> makeTx(const std::vector<size_t> &chans, HostFormat hf, uint8_t wireFormat);

private:
    void open(const Args &args);

    std::unique_ptr<Transport> t_;
    std::unique_ptr<RpcClient> rpc_;
    DeviceInfo info_;
};

} // namespace kc705
