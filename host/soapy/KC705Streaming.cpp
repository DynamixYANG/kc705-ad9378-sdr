#include <SoapySDR/Errors.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Time.hpp>

#include <stdexcept>

#include "KC705Device.hpp"
#include "kc705/kc705_regmap.h"

static_assert(kc705::kTimeout == SOAPY_SDR_TIMEOUT && kc705::kOverflow == SOAPY_SDR_OVERFLOW &&
                  kc705::kUnderflow == SOAPY_SDR_UNDERFLOW && kc705::kTimeError == SOAPY_SDR_TIME_ERROR &&
                  kc705::kNotSupported == SOAPY_SDR_NOT_SUPPORTED && kc705::kStreamError == SOAPY_SDR_STREAM_ERROR,
              "stream codes must match SoapySDR");
static_assert(kc705::kFlagEndBurst == SOAPY_SDR_END_BURST && kc705::kFlagHasTime == SOAPY_SDR_HAS_TIME &&
                  kc705::kFlagMoreFragments == SOAPY_SDR_MORE_FRAGMENTS,
              "stream flags must match SoapySDR");

struct KC705Device::StreamHandle {
    int direction;
    std::unique_ptr<kc705::RxStream> rx;
    std::unique_ptr<kc705::TxStream> tx;
};

std::vector<std::string> KC705Device::getStreamFormats(const int, const size_t) const
{
    return {SOAPY_SDR_CF32, SOAPY_SDR_CS16, SOAPY_SDR_CS12};
}

std::string KC705Device::getNativeStreamFormat(const int, const size_t, double &fullScale) const
{
    if (wireFormat_ == KC705_FORMAT_SC12) {
        fullScale = 2048;
        return SOAPY_SDR_CS12;
    }
    fullScale = 32768;
    return SOAPY_SDR_CS16;
}

SoapySDR::ArgInfoList KC705Device::getStreamArgsInfo(const int, const size_t) const
{
    SoapySDR::ArgInfoList l;
    SoapySDR::ArgInfo wf;
    wf.key = "wire_format";
    wf.name = "Wire format";
    wf.description = "Sample format on PCIe / SFP; sc12 needs SYS.CAPS.SC12";
    wf.type = SoapySDR::ArgInfo::STRING;
    wf.value = wireFormat_ == KC705_FORMAT_SC12 ? "sc12" : "sc16";
    wf.options = {"sc16", "sc12"};
    l.push_back(wf);
    SoapySDR::ArgInfo pb;
    pb.key = "payload_bytes";
    pb.name = "ORx payload bytes per packet";
    pb.type = SoapySDR::ArgInfo::INT;
    pb.value = "0";
    pb.description = "0 = transport default (PCIe 64 KiB, UDP 8 KiB)";
    l.push_back(pb);
    return l;
}

SoapySDR::Stream *KC705Device::setupStream(const int direction, const std::string &format, const std::vector<size_t> &channelsIn,
                                           const SoapySDR::Kwargs &args)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (rxMode_ == "spectrum" && direction == SOAPY_SDR_RX)
        throw std::runtime_error("KC705: spectrum mode streams are not implemented yet; set rx_mode=iq");
    std::vector<size_t> chans = channelsIn.empty() ? std::vector<size_t>{0} : channelsIn;
    if (direction == SOAPY_SDR_RX && !useCase_.orxEnable)
        throw std::runtime_error("KC705: use case " + useCase_.name + " has no ORx");
    if (direction == SOAPY_SDR_TX)
        for (size_t c : chans)
            if (c < 2 && !(useCase_.txMask & (1u << c)))
                throw std::runtime_error("KC705: Tx" + std::to_string(c + 1) + " is off in use case " + useCase_.name);
    const auto hf = kc705::parseHostFormat(format);
    uint8_t wf = wireFormat_;
    auto it = args.find("wire_format");
    if (it != args.end()) wf = it->second == "sc12" ? KC705_FORMAT_SC12 : KC705_FORMAT_SC16;

    // continuous streams must fit the host link (DDR3 bursts are not limited by it)
    if (direction == SOAPY_SDR_RX && rxLog2_ && chans.size() > 1)
        throw std::runtime_error("KC705: FPGA decimation carries one ORx stream");
    const std::string over =
        kc705::checkStreamFits(link_, direction == SOAPY_SDR_TX, hostRate(direction), chans.size(), wf, rate_);
    if (!over.empty()) throw std::runtime_error("KC705: " + over);

    auto *h = new StreamHandle;
    h->direction = direction;
    try {
        if (direction == SOAPY_SDR_RX) {
            if (rxStream_) throw std::runtime_error("KC705: only one RX stream at a time");
            uint32_t payload = uint32_t(kc705::argInt(kc705::Args(args.begin(), args.end()), "payload_bytes", 0));
            h->rx = dev_->makeRx(chans, hf, wf, payload);
            rxStream_ = h;
        } else {
            if (txStream_) throw std::runtime_error("KC705: only one TX stream at a time");
            h->tx = dev_->makeTx(chans, hf, wf);
            txStream_ = h;
        }
    } catch (...) {
        delete h;
        throw;
    }
    return reinterpret_cast<SoapySDR::Stream *>(h);
}

void KC705Device::closeStream(SoapySDR::Stream *stream)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (h == rxStream_) rxStream_ = nullptr;
    if (h == txStream_) txStream_ = nullptr;
    delete h;
}

size_t KC705Device::getStreamMTU(SoapySDR::Stream *stream) const
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (h->rx) return h->rx->mtu();
    return h->tx->running() ? h->tx->mtu() : 2048;
}

int KC705Device::activateStream(SoapySDR::Stream *stream, const int flags, const long long timeNs, const size_t numElems)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (h->rx) {
        const bool timed = (flags & SOAPY_SDR_HAS_TIME) != 0;
        const uint64_t ticks = timed ? uint64_t(SoapySDR::timeNsToTicks(timeNs, rate_)) : 0;
        const uint64_t num = (flags & SOAPY_SDR_END_BURST) ? numElems : 0;
        h->rx->start(timed, ticks, num);
    } else {
        h->tx->start();
    }
    return 0;
}

int KC705Device::deactivateStream(SoapySDR::Stream *stream, const int, const long long)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (h->rx) h->rx->stop();
    else h->tx->stop();
    return 0;
}

// The data-path calls do not take mu_: each stream is used from one thread, and the transports are thread safe.

int KC705Device::readStream(SoapySDR::Stream *stream, void *const *buffs, const size_t numElems, int &flags, long long &timeNs,
                            const long timeoutUs)
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (!h->rx) return SOAPY_SDR_NOT_SUPPORTED;
    uint64_t ticks = 0;
    int r = h->rx->read(buffs, numElems, flags, ticks, timeoutUs);
    if (r >= 0 && (flags & SOAPY_SDR_HAS_TIME)) timeNs = SoapySDR::ticksToTimeNs((long long)ticks, rate_);
    return r;
}

int KC705Device::writeStream(SoapySDR::Stream *stream, const void *const *buffs, const size_t numElems, int &flags,
                             const long long timeNs, const long timeoutUs)
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (!h->tx) return SOAPY_SDR_NOT_SUPPORTED;
    const uint64_t ticks = (flags & SOAPY_SDR_HAS_TIME) ? uint64_t(SoapySDR::timeNsToTicks(timeNs, rate_)) : 0;
    return h->tx->write(buffs, numElems, flags, ticks, timeoutUs);
}

int KC705Device::readStreamStatus(SoapySDR::Stream *stream, size_t &chanMask, int &flags, long long &timeNs, const long timeoutUs)
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (!h->tx) return SOAPY_SDR_NOT_SUPPORTED;
    uint64_t ticks = 0;
    int r = h->tx->readStatus(flags, ticks, timeoutUs);
    chanMask = 0x3;
    timeNs = SoapySDR::ticksToTimeNs((long long)ticks, rate_);
    return r;
}

size_t KC705Device::getNumDirectAccessBuffers(SoapySDR::Stream *stream)
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    return h->rx ? 1 : 0;
}

int KC705Device::acquireReadBuffer(SoapySDR::Stream *stream, size_t &handle, const void **buffs, int &flags, long long &timeNs,
                                   const long timeoutUs)
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (!h->rx) return SOAPY_SDR_NOT_SUPPORTED;
    uint64_t ticks = 0;
    const void *p = nullptr;
    int r = h->rx->acquire(p, flags, ticks, timeoutUs);
    if (r < 0) return r;
    handle = 0;
    buffs[0] = p;
    timeNs = SoapySDR::ticksToTimeNs((long long)ticks, rate_);
    return r;
}

void KC705Device::releaseReadBuffer(SoapySDR::Stream *stream, const size_t)
{
    auto *h = reinterpret_cast<StreamHandle *>(stream);
    if (h->rx) h->rx->release();
}
