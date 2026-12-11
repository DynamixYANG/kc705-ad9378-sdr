#include "KC705Device.hpp"

#include <SoapySDR/Errors.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Time.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

using kc705::Args;

namespace {

constexpr uint32_t kTrackOrx1Qec = 0x04, kTrackTx1Lol = 0x10, kTrackTx1Qec = 0x40;

Args toArgs(const SoapySDR::Kwargs &k) { return Args(k.begin(), k.end()); }

} // namespace

KC705Device::KC705Device(const SoapySDR::Kwargs &kw)
{
    const Args args = toArgs(kw);
    dev_ = std::make_unique<kc705::Device>(args);
    const auto &info = dev_->info();
    SoapySDR::logf(SOAPY_SDR_INFO, "KC705: %s via %s, FPGA %s, serial %s", info.address.c_str(), info.transport.c_str(),
                   info.fpgaVersionString().c_str(), info.serial.c_str());

    const std::string fmt = kc705::argOr(args, "format", "sc16");
    if (fmt == "sc16") wireFormat_ = KC705_FORMAT_SC16;
    else if (fmt == "sc12") wireFormat_ = KC705_FORMAT_SC12;
    else throw std::runtime_error("KC705: format must be sc16 or sc12");

    const std::string profile = kc705::argOr(args, "profile", "");
    dev_->waitRadioReady(kc705::argDouble(args, "ready_timeout", 120.0), true, profile);

    link_ = kc705::detectLink(dev_->transport(), args);
    SoapySDR::logf(SOAPY_SDR_INFO, "KC705: host link %s, %.2f GB/s per direction for samples", link_.desc.c_str(),
                   link_.c2hBytesPerSec / 1e9);
    numOrx_ = (info.caps & KC705_SYS_CAPS_NUM_ORX_MASK) >> KC705_SYS_CAPS_NUM_ORX_SHIFT;
    if (numOrx_ < 1) numOrx_ = 1;
    auto &rpc = dev_->rpc();
    const std::string orxIn = kc705::argOr(args, "orx_input", "");
    if (!orxIn.empty()) rpc.orxSelect(orxIn == "ORX2" || orxIn == "2" ? 1u : 0u);
    ranges_ = rpc.ranges();
    for (const auto &name : rpc.profileList()) profiles_.push_back(rpc.profileInfo(name));
    useCases_ = rpc.useCaseList();
    const std::string uc = kc705::argOr(args, "use_case", "");
    if (!uc.empty() && uc != rpc.useCaseInfo().name) {
        SoapySDR::logf(SOAPY_SDR_INFO, "KC705: use case %s (re-init)", uc.c_str());
        rpc.useCaseSet(uc, profile);
    }
    refreshProfile();
    if (!profile.empty() && profile != active_.name) {
        SoapySDR::logf(SOAPY_SDR_INFO, "KC705: loading profile %s (JESD re-link)", profile.c_str());
        rpc.profileLoad(profile);
        refreshProfile();
    }

    const std::string clk = kc705::argOr(args, "clock_source", "");
    if (!clk.empty()) setClockSource(clk);
    const std::string ts = kc705::argOr(args, "time_source", "");
    if (!ts.empty()) setTimeSource(ts == "pps" ? "external" : ts);

    burst_ = std::make_unique<kc705::BurstManager>(dev_->transport());
    SoapySDR::logf(SOAPY_SDR_INFO, "KC705: profile %s, %.3f MSPS", active_.name.c_str(), rate_ / 1e6);
}

KC705Device::~KC705Device() = default;

void KC705Device::refreshProfile()
{
    active_ = dev_->rpc().profileInfo("");
    useCase_ = dev_->rpc().useCaseInfo("");
    rate_ = dev_->sampleRate();
    txLog2_ = rxLog2_ = 0;
    if (dev_->hasResampler()) {
        txLog2_ = dev_->txRateLog2();
        rxLog2_ = dev_->orxRateLog2();
    }
}

void KC705Device::checkChannel(const int direction, const size_t channel) const
{
    const size_t n = getNumChannels(direction);
    if (channel >= n)
        throw std::runtime_error("KC705: channel " + std::to_string(channel) + " out of range (0-" + std::to_string(n - 1) + ")");
}

uint32_t KC705Device::orxInput() const { return dev_->rpc().orxInput().first; }

// ------------------------------------------------------------------------------------------- identification

std::string KC705Device::getDriverKey() const { return "kc705"; }
std::string KC705Device::getHardwareKey() const { return "KC705+AD9378"; }

SoapySDR::Kwargs KC705Device::getHardwareInfo() const
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    const auto &i = dev_->info();
    SoapySDR::Kwargs k;
    k["transport"] = i.transport;
    k["address"] = i.address;
    k["serial"] = i.serial;
    k["fpga_version"] = i.fpgaVersionString();
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u", i.protoVersion >> 16, i.protoVersion & 0xFFFF);
    k["protocol"] = buf;
    std::snprintf(buf, sizeof(buf), "0x%08x", i.caps);
    k["caps"] = buf;
    try {
        auto v = dev_->rpc().version();
        if (v.size() >= 2) {
            std::snprintf(buf, sizeof(buf), "%u.%u.%u", v[0] >> 24, (v[0] >> 16) & 0xFF, v[0] & 0xFFFF);
            k["firmware_version"] = buf;
            std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", v[1] >> 24, (v[1] >> 16) & 0xFF, (v[1] >> 8) & 0xFF, v[1] & 0xFF);
            k["talise_api"] = buf;
        }
    } catch (...) {
    }
    k["profile"] = active_.name;
    k["use_case"] = useCase_.name;
    k["link"] = link_.desc;
    return k;
}

// TX: Tx1, Tx2. RX: one stream per ORx path; the AD9378-2 has one ORx path whose input (ORX1 / ORX2) is the
// RX antenna.
size_t KC705Device::getNumChannels(const int direction) const { return direction == SOAPY_SDR_TX ? 2 : numOrx_; }
bool KC705Device::getFullDuplex(const int, const size_t) const { return true; }

// ------------------------------------------------------------------------------------------- antennas

std::vector<std::string> KC705Device::listAntennas(const int direction, const size_t) const
{
    if (direction == SOAPY_SDR_TX) return {"TX"};
    return {"ORX1", "ORX2"};
}
void KC705Device::setAntenna(const int direction, const size_t channel, const std::string &name)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    checkChannel(direction, channel);
    if (direction == SOAPY_SDR_TX) {
        if (name != "TX") throw std::runtime_error("KC705: no antenna " + name);
        return;
    }
    if (name != "ORX1" && name != "ORX2") throw std::runtime_error("KC705: no antenna " + name + " (ORX1 or ORX2)");
    const uint32_t in = name == "ORX2" ? 1u : 0u;
    const auto cur = dev_->rpc().orxInput();
    if (cur.first == in) return;
    // above 200 MHz ORx bandwidth the input is fixed at init: switching re-initialises the radio
    if (!cur.second && (rxStream_ || txStream_))
        throw std::runtime_error("KC705: close streams first; this profile re-initialises the radio to change the ORx input");
    dev_->rpc().orxSelect(in);
}
std::string KC705Device::getAntenna(const int direction, const size_t channel) const
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    checkChannel(direction, channel);
    if (direction == SOAPY_SDR_TX) return "TX";
    return orxInput() ? "ORX2" : "ORX1";
}

// ------------------------------------------------------------------------------------------- corrections

uint32_t KC705Device::trackBit(const int direction, const size_t channel, bool iq) const
{
    checkChannel(direction, channel);
    if (direction == SOAPY_SDR_TX) return (iq ? kTrackTx1Qec : kTrackTx1Lol) << channel;
    return iq ? (kTrackOrx1Qec << orxInput()) : 0;
}

void KC705Device::setTrack(uint32_t bit, bool on)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    uint32_t m = dev_->rpc().trackCalGet();
    m = on ? (m | bit) : (m & ~bit);
    dev_->rpc().trackCalEnable(m);
}

bool KC705Device::hasDCOffsetMode(const int direction, const size_t) const { return direction == SOAPY_SDR_TX; }
void KC705Device::setDCOffsetMode(const int direction, const size_t channel, const bool automatic)
{
    uint32_t b = trackBit(direction, channel, false);
    if (!b) throw std::runtime_error("KC705: no DC offset tracking on ORx");
    setTrack(b, automatic);
}
bool KC705Device::getDCOffsetMode(const int direction, const size_t channel) const
{
    uint32_t b = trackBit(direction, channel, false);
    std::lock_guard<std::recursive_mutex> g(mu_);
    return b && (dev_->rpc().trackCalGet() & b);
}
bool KC705Device::hasIQBalanceMode(const int, const size_t) const { return true; }
void KC705Device::setIQBalanceMode(const int direction, const size_t channel, const bool automatic)
{
    setTrack(trackBit(direction, channel, true), automatic);
}
bool KC705Device::getIQBalanceMode(const int direction, const size_t channel) const
{
    uint32_t b = trackBit(direction, channel, true);
    std::lock_guard<std::recursive_mutex> g(mu_);
    return dev_->rpc().trackCalGet() & b;
}

// ------------------------------------------------------------------------------------------- gain
// TX: gain = -attenuation (dB), Talise steps of 0.05 dB. ORx: gain table index mapped to dB.

std::vector<std::string> KC705Device::listGains(const int direction, const size_t) const
{
    return {direction == SOAPY_SDR_TX ? "ATT" : "ORX"};
}

void KC705Device::setGain(const int direction, const size_t channel, const double value)
{
    checkChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (direction == SOAPY_SDR_TX) {
        double att = std::min(double(ranges_.txAttenMaxMdb), std::max(double(ranges_.txAttenMinMdb), -value * 1000.0));
        uint32_t step = std::max<uint32_t>(1, ranges_.txAttenStepMdb);
        uint32_t mdb = uint32_t(std::lround(att / step)) * step;
        dev_->rpc().setTxAtten(uint32_t(channel), mdb);
    } else {
        const double maxDb = ranges_.orxGainMaxMdb / 1000.0, minDb = ranges_.orxGainMinMdb / 1000.0;
        const double v = std::min(maxDb, std::max(minDb, value));
        const double span = double(ranges_.orxIndexMax - ranges_.orxIndexMin);
        const double perIndex = span > 0 ? (maxDb - minDb) / span : 1.0;
        long idx = long(ranges_.orxIndexMax) - std::lround((maxDb - v) / perIndex);
        dev_->rpc().setOrxGainIndex(orxInput(), uint32_t(std::max<long>(ranges_.orxIndexMin, idx)));
    }
}

void KC705Device::setGain(const int direction, const size_t channel, const std::string &, const double value)
{
    setGain(direction, channel, value);
}

double KC705Device::getGain(const int direction, const size_t channel) const
{
    checkChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (direction == SOAPY_SDR_TX) return -double(dev_->rpc().getTxAtten(uint32_t(channel))) / 1000.0;
    return dev_->rpc().getOrxGain(orxInput()).second / 1000.0;
}

double KC705Device::getGain(const int direction, const size_t channel, const std::string &) const
{
    return getGain(direction, channel);
}

SoapySDR::Range KC705Device::getGainRange(const int direction, const size_t) const
{
    if (direction == SOAPY_SDR_TX)
        return SoapySDR::Range(-double(ranges_.txAttenMaxMdb) / 1000.0, -double(ranges_.txAttenMinMdb) / 1000.0,
                               double(ranges_.txAttenStepMdb) / 1000.0);
    const double span = double(ranges_.orxIndexMax - ranges_.orxIndexMin);
    const double step = span > 0 ? (ranges_.orxGainMaxMdb - ranges_.orxGainMinMdb) / 1000.0 / span : 0.0;
    return SoapySDR::Range(ranges_.orxGainMinMdb / 1000.0, ranges_.orxGainMaxMdb / 1000.0, step);
}

SoapySDR::Range KC705Device::getGainRange(const int direction, const size_t channel, const std::string &) const
{
    return getGainRange(direction, channel);
}

// ------------------------------------------------------------------------------------------- frequency
// Tx and ORx share the RF PLL, so tuning one direction tunes both, except in use cases that put the ORx on
// the AUX PLL: then RX tunes the AUX LO and TX the RF PLL.

static uint32_t loFor(const kc705::UseCaseInfo &u, const int direction)
{
    return direction == SOAPY_SDR_RX && u.orxLo == KC705_LO_AUX_LO ? KC705_LO_AUX_LO : KC705_LO_RF_PLL;
}

void KC705Device::setFrequency(const int direction, const size_t channel, const double frequency, const SoapySDR::Kwargs &args)
{
    setFrequency(direction, channel, "RF", frequency, args);
}

void KC705Device::setFrequency(const int direction, const size_t channel, const std::string &name, const double frequency,
                               const SoapySDR::Kwargs &)
{
    checkChannel(direction, channel);
    if (name != "RF") throw std::runtime_error("KC705: unknown frequency component " + name);
    std::lock_guard<std::recursive_mutex> g(mu_);
    dev_->rpc().setLo(loFor(useCase_, direction), uint64_t(std::llround(frequency)));
}

double KC705Device::getFrequency(const int direction, const size_t channel) const { return getFrequency(direction, channel, "RF"); }

double KC705Device::getFrequency(const int direction, const size_t channel, const std::string &) const
{
    checkChannel(direction, channel);
    std::lock_guard<std::recursive_mutex> g(mu_);
    return double(dev_->rpc().getLo(loFor(useCase_, direction)));
}

std::vector<std::string> KC705Device::listFrequencies(const int, const size_t) const { return {"RF"}; }

SoapySDR::RangeList KC705Device::getFrequencyRange(const int, const size_t) const
{
    return {SoapySDR::Range(double(ranges_.loMinHz), double(ranges_.loMaxHz))};
}

SoapySDR::RangeList KC705Device::getFrequencyRange(const int direction, const size_t channel, const std::string &) const
{
    return getFrequencyRange(direction, channel);
}

// ------------------------------------------------------------------------------------------- rate / bandwidth

unsigned KC705Device::maxLog2() const { return dev_->hasResampler() ? 3u : 0u; }

// Host rate = profile rate / 2^n: the converters and JESD link stay at the profile rate and the FPGA
// interpolates (Tx) / decimates (ORx) by 1, 2, 4 or 8 with halfband filters. A rate that the active profile
// reaches only changes the FPGA factor; another profile is loaded (JESD re-link) only when needed.
void KC705Device::setSampleRate(const int direction, const size_t, const double rate)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (std::fabs(rate - hostRate(direction)) < 1.0) return;
    auto match = [&](double fs) -> int {
        for (unsigned n = 0; n <= maxLog2(); n++)
            if (std::fabs(fs / double(1u << n) - rate) < 1.0) return int(n);
        return -1;
    };
    if (rxStream_ || txStream_) throw std::runtime_error("KC705: close streams before changing the sample rate");
    int n = match(rate_);
    if (n < 0) {
        const kc705::ProfileInfo *best = nullptr;
        int bestN = 99;
        for (const auto &p : profiles_) {
            const int m = match(p.sampleRate);
            if (m >= 0 && m < bestN) best = &p, bestN = m;
        }
        if (!best) {
            std::ostringstream os;
            os << "KC705: " << rate / 1e6 << " MSPS is not a profile rate / 1, 2, 4 or 8 (";
            for (auto r : listSampleRates(direction, 0)) os << r / 1e6 << " ";
            os << "MSPS)";
            throw std::runtime_error(os.str());
        }
        SoapySDR::logf(SOAPY_SDR_INFO, "KC705: %.3f MSPS needs profile %s, re-linking JESD", rate / 1e6, best->name.c_str());
        const unsigned keepTx = txLog2_, keepRx = rxLog2_;
        dev_->rpc().profileLoad(best->name);
        refreshProfile();
        txLog2_ = keepTx, rxLog2_ = keepRx;
        n = bestN;
    }
    log2For(direction) = unsigned(n);
    dev_->setRateLog2(txLog2_, rxLog2_);
    if (n > 0)
        SoapySDR::logf(SOAPY_SDR_INFO, "KC705: %s %.3f MSPS = %.3f MSPS / %u (FPGA %s)",
                       direction == SOAPY_SDR_TX ? "Tx" : "ORx", rate / 1e6, rate_ / 1e6, 1u << n,
                       direction == SOAPY_SDR_TX ? "interpolation" : "decimation");
}

double KC705Device::getSampleRate(const int direction, const size_t) const { return hostRate(direction); }

std::vector<double> KC705Device::listSampleRates(const int, const size_t) const
{
    std::set<double> s;
    for (const auto &p : profiles_)
        for (unsigned n = 0; n <= maxLog2(); n++) s.insert(p.sampleRate / double(1u << n));
    return {s.begin(), s.end()};
}

SoapySDR::RangeList KC705Device::getSampleRateRange(const int direction, const size_t channel) const
{
    SoapySDR::RangeList r;
    for (double v : listSampleRates(direction, channel)) r.emplace_back(v, v);
    return r;
}

void KC705Device::setBandwidth(const int direction, const size_t channel, const double bw)
{
    if (std::fabs(bw - getBandwidth(direction, channel)) > 1.0)
        SoapySDR::logf(SOAPY_SDR_DEBUG, "KC705: bandwidth is fixed by the profile and rate, ignoring %.3f MHz", bw / 1e6);
}

// Profile RF bandwidth, narrowed by the FPGA halfbands to 80 % of the host rate when they are in use.
double KC705Device::getBandwidth(const int direction, const size_t) const
{
    const double bw = direction == SOAPY_SDR_TX ? active_.txBw : active_.orxBw;
    return log2For(direction) ? std::min(bw, 0.8 * hostRate(direction)) : bw;
}

std::vector<double> KC705Device::listBandwidths(const int direction, const size_t channel) const
{
    return {getBandwidth(direction, channel)};
}

// ------------------------------------------------------------------------------------------- clocking / time

std::vector<std::string> KC705Device::listClockSources() const { return {"internal", "external"}; }

void KC705Device::setClockSource(const std::string &source)
{
    uint32_t s;
    if (source == "internal") s = KC705_CLK_INTERNAL;
    else if (source == "external") s = KC705_CLK_EXTERNAL_10M;
    else throw std::runtime_error("KC705: clock source must be internal or external");
    std::lock_guard<std::recursive_mutex> g(mu_);
    dev_->rpc().call(KC705_OP_CLK_SELECT, {s});
    clockSource_ = source;
}

std::string KC705Device::getClockSource() const { return clockSource_; }

std::vector<std::string> KC705Device::listTimeSources() const { return {"internal", "external"}; }

void KC705Device::setTimeSource(const std::string &source)
{
    uint32_t s;
    if (source == "internal") s = 0;
    else if (source == "external" || source == "pps") s = 1;
    else throw std::runtime_error("KC705: time source must be internal or external");
    std::lock_guard<std::recursive_mutex> g(mu_);
    dev_->transport().write32(KC705_TIME_CFG, s);
    timeSource_ = s ? "external" : "internal";
}

std::string KC705Device::getTimeSource() const { return timeSource_; }

bool KC705Device::hasHardwareTime(const std::string &what) const { return what.empty() || what == "PPS"; }

long long KC705Device::getHardwareTime(const std::string &what) const
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    uint64_t ticks = what == "PPS" ? dev_->lastPpsTime() : dev_->timeNow();
    return SoapySDR::ticksToTimeNs((long long)ticks, rate_);
}

void KC705Device::setHardwareTime(const long long timeNs, const std::string &what)
{
    if (!what.empty() && what != "PPS") throw std::runtime_error("KC705: setHardwareTime: unknown event " + what);
    std::lock_guard<std::recursive_mutex> g(mu_);
    dev_->setTime(uint64_t(SoapySDR::timeNsToTicks(timeNs, rate_)), what == "PPS");
}

// ------------------------------------------------------------------------------------------- sensors

std::vector<std::string> KC705Device::listSensors() const
{
    return {"jesd_tx_lock", "jesd_rx_lock", "lo_locked", "temperature", "radio_state", "orx_overflows", "tx_underflows", "tx_late",
            "link_capacity"};
}

SoapySDR::ArgInfo KC705Device::getSensorInfo(const std::string &key) const
{
    SoapySDR::ArgInfo a;
    a.key = key;
    a.name = key;
    if (key == "jesd_tx_lock" || key == "jesd_rx_lock" || key == "lo_locked") a.type = SoapySDR::ArgInfo::BOOL;
    else if (key == "temperature") {
        a.type = SoapySDR::ArgInfo::FLOAT;
        a.units = "C";
    } else if (key == "radio_state") a.type = SoapySDR::ArgInfo::STRING;
    else if (key == "link_capacity") {
        a.type = SoapySDR::ArgInfo::FLOAT;
        a.units = "MB/s";
        a.description = "Sample payload the host link carries per direction (" + link_.desc + ")";
    }
    else a.type = SoapySDR::ArgInfo::INT;
    return a;
}

std::string KC705Device::readSensor(const std::string &key) const
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    auto &t = dev_->transport();
    if (key == "jesd_tx_lock" || key == "jesd_rx_lock") {
        auto s = dev_->rpc().status();
        return (s.jesdFlags & (key == "jesd_tx_lock" ? 1u : 2u)) ? "true" : "false";
    }
    if (key == "lo_locked") return (dev_->rpc().status().loLockedMask & 1) ? "true" : "false";
    if (key == "link_capacity") return std::to_string(std::lround(link_.c2hBytesPerSec / 1e6));
    if (key == "temperature") {
        char b[32];
        std::snprintf(b, sizeof(b), "%.1f", dev_->rpc().temperatureMdegc() / 1000.0);
        return b;
    }
    if (key == "radio_state") {
        auto s = dev_->rpc().status();
        std::string r = kc705::stepName(s.ready ? KC705_STEP_READY : s.step);
        if (s.errCode) r += " error " + std::to_string(s.errCode) + " at " + kc705::stepName(s.errStep);
        return r;
    }
    if (key == "orx_overflows") return std::to_string(t.read32(KC705_ORX_OVERFLOWS));
    if (key == "tx_underflows") return std::to_string(t.read32(KC705_TX_UNDERFLOWS));
    if (key == "tx_late") return std::to_string(t.read32(KC705_TX_LATE));
    throw std::runtime_error("KC705: unknown sensor " + key);
}

// ------------------------------------------------------------------------------------------- settings

SoapySDR::ArgInfoList KC705Device::getSettingInfo() const
{
    SoapySDR::ArgInfoList l;
    auto add = [&](const std::string &key, const std::string &desc, SoapySDR::ArgInfo::Type type, const std::string &def,
                   std::vector<std::string> opts = {}) {
        SoapySDR::ArgInfo a;
        a.key = key;
        a.name = key;
        a.description = desc;
        a.type = type;
        a.value = def;
        a.options = opts;
        l.push_back(a);
    };
    // Every option stays selectable (DDR3 bursts run at any rate, and the FPGA can resample for the link);
    // the label says the highest host rate that streams continuously in sc16 -- Soapy has no greyed-out state.
    std::vector<std::string> ucNames;
    for (auto &n : useCases_) {
        const auto u = dev_->rpc().useCaseInfo(n);
        double fs = 0;
        for (auto &p : profiles_)
            if (p.name == u.profile) fs = p.sampleRate;
        ucNames.push_back(n + rateLabel(fs, u));
    }
    add("use_case", "Use case preset: channels, ORx LO source, calibrations (re-initialises the radio)",
        SoapySDR::ArgInfo::STRING, useCase_.name, useCases_);
    l.back().optionNames = ucNames;
    std::vector<std::string> names, labels;
    for (auto &p : profiles_) {
        names.push_back(p.name);
        labels.push_back(p.name + rateLabel(p.sampleRate, useCase_));
    }
    add("profile", "Load a Talise profile (re-links JESD)", SoapySDR::ArgInfo::STRING, active_.name, names);
    l.back().optionNames = labels;
    add("stream_rates", "Host rates (MSPS) that stream continuously in sc16 with this use case, profile and link (read only)",
        SoapySDR::ArgInfo::STRING, streamRates());
    add("burst_channels", "Tx channels of the burst waveform, e.g. 0,1", SoapySDR::ArgInfo::STRING, "0,1");
    add("burst_load", "Upload a waveform file to DDR3 (.cs16 or .cf32, channel-interleaved)", SoapySDR::ArgInfo::STRING, "");
    add("burst_repeat", "Tx playbacks per trigger (0 = loop)", SoapySDR::ArgInfo::INT, "1");
    add("burst_capture_len", "ORx samples to capture into DDR3 (0 = no capture)", SoapySDR::ArgInfo::INT, "0");
    add("burst_trigger", "Start playback + capture: 'now' or a hardware time in ns", SoapySDR::ArgInfo::STRING, "");
    add("burst_capture", "Read the capture back into a file (.cs16 or .cf32)", SoapySDR::ArgInfo::STRING, "");
    add("cal_run", "Run Talise init calibrations with this mask (hex)", SoapySDR::ArgInfo::STRING, "");
    add("track_cals", "Talise tracking calibration mask (hex)", SoapySDR::ArgInfo::STRING, "");
    add("orx_source", "ORx data source", SoapySDR::ArgInfo::STRING, "jesd", {"jesd", "ramp", "loopback"});
    add("rx_mode", "iq = sample stream; spectrum = FPGA FFT frames (needs an FFT image)", SoapySDR::ArgInfo::STRING, "iq", {"iq", "spectrum"});
    add("tdd_enable", "Enable the TDD controller", SoapySDR::ArgInfo::BOOL, "false");
    for (const char *k : {"tdd_frame_len", "tdd_tx_on", "tdd_tx_off", "tdd_orx_on", "tdd_orx_off"})
        add(k, "TDD timing in samples", SoapySDR::ArgInfo::INT, "0");
    return l;
}

double KC705Device::maxHostRate(double fs, const kc705::UseCaseInfo &u) const
{
    if (fs <= 0) return 0;
    const unsigned nTx = popcount(u.txMask), nOrx = u.orxEnable ? unsigned(numOrx_) : 0u;
    const double tx = nTx ? kc705::maxStreamRate(link_, true, fs, nTx, KC705_FORMAT_SC16, maxLog2()) : fs;
    const double rx = nOrx ? kc705::maxStreamRate(link_, false, fs, nOrx, KC705_FORMAT_SC16, maxLog2()) : fs;
    return std::min(tx, rx);
}

std::string KC705Device::rateLabel(double fs, const kc705::UseCaseInfo &u) const
{
    const double m = maxHostRate(fs, u);
    if (fs <= 0 || std::fabs(m - fs) < 1.0) return "";
    if (m <= 0) return " (burst only on " + link_.desc + ")";
    char b[64];
    std::snprintf(b, sizeof(b), " (stream <= %.2f MSPS)", m / 1e6);
    return b;
}

std::string KC705Device::streamRates() const
{
    std::ostringstream os;
    const unsigned nTx = popcount(useCase_.txMask), nOrx = useCase_.orxEnable ? unsigned(numOrx_) : 0u;
    for (int dir : {SOAPY_SDR_TX, SOAPY_SDR_RX}) {
        const unsigned n = dir == SOAPY_SDR_TX ? nTx : nOrx;
        if (!n) continue;
        os << (os.tellp() > 0 ? "; " : "") << (dir == SOAPY_SDR_TX ? "tx " : "orx ");
        bool any = false;
        for (unsigned k = 0; k <= maxLog2(); k++) {
            const double r = rate_ / double(1u << k);
            if (!kc705::checkStreamFits(link_, dir == SOAPY_SDR_TX, r, n, KC705_FORMAT_SC16).empty()) continue;
            os << (any ? "," : "") << r / 1e6;
            any = true;
        }
        if (!any) os << "none (burst only)";
    }
    return os.str();
}

std::vector<size_t> KC705Device::parseChannels(const std::string &s) const
{
    std::vector<size_t> out;
    std::stringstream ss(s);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        if (tok.empty()) continue;
        size_t c = std::stoul(tok);
        if (c > 1) throw std::runtime_error("KC705: channel " + tok + " out of range");
        out.push_back(c);
    }
    if (out.empty()) throw std::runtime_error("KC705: no channels given");
    return out;
}

static uint32_t tddReg(const std::string &k)
{
    if (k == "tdd_frame_len") return KC705_TDD_FRAME_LEN;
    if (k == "tdd_tx_on") return KC705_TDD_TX_ON;
    if (k == "tdd_tx_off") return KC705_TDD_TX_OFF;
    if (k == "tdd_orx_on") return KC705_TDD_ORX_ON;
    if (k == "tdd_orx_off") return KC705_TDD_ORX_OFF;
    return 0;
}

void KC705Device::writeSetting(const std::string &key, const std::string &value)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    auto &t = dev_->transport();
    if (key == "use_case") {
        if (rxStream_ || txStream_) throw std::runtime_error("KC705: close streams before changing the use case");
        dev_->rpc().useCaseSet(value);
        refreshProfile();
    } else if (key == "profile") {
        if (rxStream_ || txStream_) throw std::runtime_error("KC705: close streams before loading a profile");
        dev_->rpc().profileLoad(value);
        refreshProfile();
    } else if (key == "burst_channels") {
        burstChans_ = parseChannels(value);
    } else if (key == "burst_load") {
        burstLoadFile(value);
    } else if (key == "burst_repeat") {
        burstRepeat_ = uint32_t(std::stoul(value));
    } else if (key == "burst_capture_len") {
        burstCaptureLen_ = size_t(std::stoull(value));
    } else if (key == "burst_trigger") {
        kc705::BurstArm a;
        a.play = t.read32(KC705_BURST_TX_LEN) != 0;
        a.capture = burstCaptureLen_ > 0;
        a.captureTimes = burstCaptureLen_;
        a.captureChans.clear();
        for (size_t c = 0; c < numOrx_; c++) a.captureChans.push_back(c);
        a.repeat = burstRepeat_;
        a.immediate = value == "now" || value.empty();
        if (!a.immediate) a.trigTicks = uint64_t(SoapySDR::timeNsToTicks(std::stoll(value), rate_));
        burst_->arm(a);
    } else if (key == "burst_capture") {
        burstCaptureFile(value);
    } else if (key == "cal_run") {
        dev_->rpc().callJob(KC705_OP_CAL_RUN, {uint32_t(std::stoul(value, nullptr, 0))}, 120.0);
    } else if (key == "track_cals") {
        dev_->rpc().trackCalEnable(uint32_t(std::stoul(value, nullptr, 0)));
    } else if (key == "orx_source") {
        uint32_t s = value == "jesd" ? 0 : value == "ramp" ? 1 : value == "loopback" ? 2 : 99;
        if (s == 99) throw std::runtime_error("KC705: orx_source must be jesd, ramp or loopback");
        t.write32(KC705_ORX_SRC, s);
    } else if (key == "rx_mode") {
        if (value == "spectrum" && !dev_->hasCap(KC705_SYS_CAPS_FFT_MASK))
            throw std::runtime_error("KC705: this FPGA image has no spectrum (FFT) mode");
        if (value != "iq" && value != "spectrum") throw std::runtime_error("KC705: rx_mode must be iq or spectrum");
        rxMode_ = value;
        t.write32(KC705_SPEC_CTRL, value == "spectrum" ? KC705_SPEC_CTRL_ENABLE_MASK : 0);
    } else if (key == "tdd_enable") {
        t.write32(KC705_TDD_CTRL, (value == "true" || value == "1") ? KC705_TDD_CTRL_ENABLE_MASK : 0);
    } else if (uint32_t r = tddReg(key)) {
        t.write32(r, uint32_t(std::stoul(value)));
    } else {
        throw std::runtime_error("KC705: unknown setting " + key);
    }
}

std::string KC705Device::readSetting(const std::string &key) const
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    auto &t = dev_->transport();
    if (key == "profile") return active_.name;
    if (key == "use_case") return useCase_.name;
    if (key == "stream_rates") return streamRates();
    if (key == "burst_status") {
        uint32_t s = t.read32(KC705_BURST_STATUS);
        std::string r;
        if (s & KC705_BURST_STATUS_ARMED_MASK) r += "armed ";
        if (s & KC705_BURST_STATUS_RUNNING_MASK) r += "running ";
        if (s & KC705_BURST_STATUS_DONE_MASK) r += "done ";
        if (s & KC705_BURST_STATUS_ERROR_MASK) r += "error ";
        return r.empty() ? "idle" : r.substr(0, r.size() - 1);
    }
    if (key == "burst_repeat") return std::to_string(burstRepeat_);
    if (key == "burst_capture_len") return std::to_string(burstCaptureLen_);
    if (key == "track_cals") {
        char b[16];
        std::snprintf(b, sizeof(b), "0x%x", dev_->rpc().trackCalGet());
        return b;
    }
    if (key == "orx_source") {
        static const char *n[] = {"jesd", "ramp", "loopback", "readback"};
        return n[t.read32(KC705_ORX_SRC) & 3];
    }
    if (key == "rx_mode") return rxMode_;
    if (key == "tdd_enable") return (t.read32(KC705_TDD_CTRL) & 1) ? "true" : "false";
    if (uint32_t r = tddReg(key)) return std::to_string(t.read32(r));
    throw std::runtime_error("KC705: unknown setting " + key);
}

// Waveform files: channel-interleaved samples per time, .cs16 (int16 I,Q) or .cf32 (float I,Q).
static kc705::HostFormat fileFormat(const std::string &path)
{
    auto ends = [&](const char *e) { return path.size() >= std::strlen(e) && path.compare(path.size() - std::strlen(e), std::strlen(e), e) == 0; };
    if (ends(".cf32") || ends(".fc32")) return kc705::HostFormat::CF32;
    if (ends(".cs16") || ends(".sc16")) return kc705::HostFormat::CS16;
    throw std::runtime_error("KC705: waveform file must end in .cs16 or .cf32");
}

void KC705Device::burstLoadFile(const std::string &path)
{
    const auto hf = fileFormat(path);
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("KC705: cannot open " + path);
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const size_t nCh = burstChans_.size(), bps = kc705::hostBytesPerSample(hf);
    const size_t nTimes = raw.size() / (bps * nCh);
    if (!nTimes) throw std::runtime_error("KC705: empty waveform file");
    std::vector<std::vector<uint8_t>> chans(nCh, std::vector<uint8_t>(nTimes * bps));
    for (size_t t = 0; t < nTimes; t++)
        for (size_t c = 0; c < nCh; c++) std::memcpy(&chans[c][t * bps], &raw[(t * nCh + c) * bps], bps);
    std::vector<const void *> p;
    for (auto &c : chans) p.push_back(c.data());
    size_t bytes = burst_->load(burstChans_, hf, p.data(), nTimes);
    SoapySDR::logf(SOAPY_SDR_INFO, "KC705: loaded %zu samples x %zu channels (%zu bytes) into DDR3", nTimes, nCh, bytes);
}

void KC705Device::burstCaptureFile(const std::string &path)
{
    const auto hf = fileFormat(path);
    if (!burstCaptureLen_) throw std::runtime_error("KC705: set burst_capture_len and trigger first");
    if (!burst_->waitDone(10.0)) throw std::runtime_error("KC705: burst not done");
    const size_t nCh = numOrx_, bps = kc705::hostBytesPerSample(hf), n = burstCaptureLen_ + 64;
    std::vector<std::vector<uint8_t>> chans(nCh, std::vector<uint8_t>(n * bps));
    std::vector<void *> p;
    for (auto &c : chans) p.push_back(c.data());
    uint64_t first = 0;
    size_t got = std::min(burst_->readback(hf, p.data(), n, first), burstCaptureLen_);
    std::ofstream f(path, std::ios::binary);
    for (size_t t = 0; t < got; t++)
        for (size_t c = 0; c < nCh; c++) f.write(reinterpret_cast<const char *>(&chans[c][t * bps]), std::streamsize(bps));
    SoapySDR::logf(SOAPY_SDR_INFO, "KC705: wrote %zu samples x %zu channel(s) from time %llu to %s", got, nCh, (unsigned long long)first,
                   path.c_str());
}

// ------------------------------------------------------------------------------------------- registers

std::vector<std::string> KC705Device::listRegisterInterfaces() const { return {"FPGA"}; }

void KC705Device::writeRegister(const std::string &name, const unsigned addr, const unsigned value)
{
    if (name != "FPGA") throw std::runtime_error("KC705: register interface " + name);
    std::lock_guard<std::recursive_mutex> g(mu_);
    dev_->transport().write32(addr, value);
}

unsigned KC705Device::readRegister(const std::string &name, const unsigned addr) const
{
    if (name != "FPGA") throw std::runtime_error("KC705: register interface " + name);
    std::lock_guard<std::recursive_mutex> g(mu_);
    return dev_->transport().read32(addr);
}
