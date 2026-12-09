// In-process mock transport backed by the DeviceModel. Args (all optional):
//   realtime=1|0   pace ORx by the wall clock (default 1, needed for GUI apps such as Gqrx)
//   speed=1.0      wall-clock scale for realtime mode
//   profile=NAME   profile the simulated firmware boots with (default sim_1m92 when realtime, else tx245_orx245)
//   auto_init=1|0  bring the radio up at open (default 1)
//   num_orx=1|2    ORx streams the simulated FPGA image offers (default 1, the AD9378-2 has one ORx path)
//   tone_dbfs, noise_dbfs, tone_hz, loopback_db: signal model
#include <thread>

#include "DeviceModel.hpp"
#include "MockTransport.hpp"
#include "kc705/kc705_regmap.h"

namespace kc705 {

namespace {

class MockRxLink : public RxLink {
public:
    MockRxLink(std::shared_ptr<sim::DeviceModel> m, uint32_t payload) : m_(std::move(m)), payload_(payload) {}
    size_t recv(uint8_t *buf, size_t cap, long timeoutUs) override { return m_->produceOrx(buf, cap, payload_, timeoutUs); }
    size_t maxPacket() const override { return KC705_PKT_HDR_BYTES + payload_ + 64; }

private:
    std::shared_ptr<sim::DeviceModel> m_;
    uint32_t payload_;
};

class MockTxLink : public TxLink {
public:
    MockTxLink(std::shared_ptr<sim::DeviceModel> m, size_t maxPayload) : m_(std::move(m)), max_(maxPayload) {}
    bool send(const uint8_t *pkt, size_t n, long) override
    {
        m_->consumeTx(pkt, n);
        return true;
    }
    size_t maxPayload() const override { return max_; }

private:
    std::shared_ptr<sim::DeviceModel> m_;
    size_t max_;
};

class MockTransport : public Transport {
public:
    explicit MockTransport(std::shared_ptr<sim::DeviceModel> m, uint32_t id, size_t txPayload)
        : m_(std::move(m)), id_(id), txPayload_(txPayload)
    {
    }
    std::string kind() const override { return "mock"; }
    uint32_t transportId() const override { return id_; }
    std::string address() const override { return "mock"; }
    uint32_t read32(uint32_t addr) override { return m_->read32(addr); }
    void write32(uint32_t addr, uint32_t v) override { m_->write32(addr, v); }
    std::unique_ptr<RxLink> openRx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        uint32_t p = cfg.payloadBytes ? cfg.payloadBytes : 8192;
        p = std::max(align, p / align * align);
        m_->write32(KC705_ORX_PKT_BYTES, p);
        return std::make_unique<MockRxLink>(m_, p);
    }
    std::unique_ptr<TxLink> openTx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        return std::make_unique<MockTxLink>(m_, txPayload_ / align * align);
    }

private:
    std::shared_ptr<sim::DeviceModel> m_;
    uint32_t id_;
    size_t txPayload_;
};

} // namespace

sim::ModelOptions mockOptionsFromArgs(const Args &args)
{
    sim::ModelOptions o;
    o.realtime = argInt(args, "realtime", 1) != 0;
    o.speed = argDouble(args, "speed", 1.0);
    o.autoInit = argInt(args, "auto_init", 1) != 0;
    o.numOrx = unsigned(argInt(args, "num_orx", 1));
    o.profile = argOr(args, "profile", o.realtime ? "sim_1m92" : "tx245_orx245");
    o.toneDbfs = argDouble(args, "tone_dbfs", o.toneDbfs);
    o.noiseDbfs = argDouble(args, "noise_dbfs", o.realtime ? -60.0 : o.noiseDbfs);
    o.toneRfHz = argDouble(args, "tone_hz", o.toneRfHz);
    o.loopbackDb = argDouble(args, "loopback_db", o.loopbackDb);
    return o;
}

std::unique_ptr<Transport> makeMockTransport(const Args &args)
{
    return makeMockTransport(std::make_shared<sim::DeviceModel>(mockOptionsFromArgs(args)), args);
}

std::unique_ptr<Transport> makeMockTransport(std::shared_ptr<sim::DeviceModel> model, const Args &args)
{
    uint32_t id = uint32_t(argInt(args, "mock_as", KC705_TRANSPORT_PCIE));
    size_t txPayload = size_t(argInt(args, "tx_payload", 8192));
    return std::make_unique<MockTransport>(std::move(model), id, txPayload);
}

} // namespace kc705
