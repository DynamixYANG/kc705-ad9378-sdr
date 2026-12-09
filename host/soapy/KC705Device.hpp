// SoapySDR device for KC705 + AD9378 (driver=kc705). Thin mapping onto libkc705.
#pragma once

#include <SoapySDR/Device.hpp>
#include <SoapySDR/Types.hpp>

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "kc705/Burst.hpp"
#include "kc705/Device.hpp"
#include "kc705/Link.hpp"

class KC705Device : public SoapySDR::Device {
public:
    explicit KC705Device(const SoapySDR::Kwargs &args);
    ~KC705Device() override;

    // identification
    std::string getDriverKey() const override;
    std::string getHardwareKey() const override;
    SoapySDR::Kwargs getHardwareInfo() const override;

    // channels
    size_t getNumChannels(const int direction) const override;
    bool getFullDuplex(const int direction, const size_t channel) const override;

    // streams (KC705Streaming.cpp)
    std::vector<std::string> getStreamFormats(const int direction, const size_t channel) const override;
    std::string getNativeStreamFormat(const int direction, const size_t channel, double &fullScale) const override;
    SoapySDR::ArgInfoList getStreamArgsInfo(const int direction, const size_t channel) const override;
    SoapySDR::Stream *setupStream(const int direction, const std::string &format, const std::vector<size_t> &channels,
                                  const SoapySDR::Kwargs &args) override;
    void closeStream(SoapySDR::Stream *stream) override;
    size_t getStreamMTU(SoapySDR::Stream *stream) const override;
    int activateStream(SoapySDR::Stream *stream, const int flags, const long long timeNs, const size_t numElems) override;
    int deactivateStream(SoapySDR::Stream *stream, const int flags, const long long timeNs) override;
    int readStream(SoapySDR::Stream *stream, void *const *buffs, const size_t numElems, int &flags, long long &timeNs,
                   const long timeoutUs) override;
    int writeStream(SoapySDR::Stream *stream, const void *const *buffs, const size_t numElems, int &flags,
                    const long long timeNs, const long timeoutUs) override;
    int readStreamStatus(SoapySDR::Stream *stream, size_t &chanMask, int &flags, long long &timeNs, const long timeoutUs) override;
    size_t getNumDirectAccessBuffers(SoapySDR::Stream *stream) override;
    int acquireReadBuffer(SoapySDR::Stream *stream, size_t &handle, const void **buffs, int &flags, long long &timeNs,
                          const long timeoutUs) override;
    void releaseReadBuffer(SoapySDR::Stream *stream, const size_t handle) override;

    // antennas
    std::vector<std::string> listAntennas(const int direction, const size_t channel) const override;
    void setAntenna(const int direction, const size_t channel, const std::string &name) override;
    std::string getAntenna(const int direction, const size_t channel) const override;

    // corrections (Talise tracking cals)
    bool hasDCOffsetMode(const int direction, const size_t channel) const override;
    void setDCOffsetMode(const int direction, const size_t channel, const bool automatic) override;
    bool getDCOffsetMode(const int direction, const size_t channel) const override;
    bool hasIQBalanceMode(const int direction, const size_t channel) const override;
    void setIQBalanceMode(const int direction, const size_t channel, const bool automatic) override;
    bool getIQBalanceMode(const int direction, const size_t channel) const override;

    // gain
    std::vector<std::string> listGains(const int direction, const size_t channel) const override;
    void setGain(const int direction, const size_t channel, const double value) override;
    void setGain(const int direction, const size_t channel, const std::string &name, const double value) override;
    double getGain(const int direction, const size_t channel) const override;
    double getGain(const int direction, const size_t channel, const std::string &name) const override;
    SoapySDR::Range getGainRange(const int direction, const size_t channel) const override;
    SoapySDR::Range getGainRange(const int direction, const size_t channel, const std::string &name) const override;

    // frequency
    void setFrequency(const int direction, const size_t channel, const double frequency, const SoapySDR::Kwargs &args) override;
    void setFrequency(const int direction, const size_t channel, const std::string &name, const double frequency,
                      const SoapySDR::Kwargs &args) override;
    double getFrequency(const int direction, const size_t channel) const override;
    double getFrequency(const int direction, const size_t channel, const std::string &name) const override;
    std::vector<std::string> listFrequencies(const int direction, const size_t channel) const override;
    SoapySDR::RangeList getFrequencyRange(const int direction, const size_t channel) const override;
    SoapySDR::RangeList getFrequencyRange(const int direction, const size_t channel, const std::string &name) const override;

    // sample rate and bandwidth (set by the profile)
    void setSampleRate(const int direction, const size_t channel, const double rate) override;
    double getSampleRate(const int direction, const size_t channel) const override;
    std::vector<double> listSampleRates(const int direction, const size_t channel) const override;
    SoapySDR::RangeList getSampleRateRange(const int direction, const size_t channel) const override;
    void setBandwidth(const int direction, const size_t channel, const double bw) override;
    double getBandwidth(const int direction, const size_t channel) const override;
    std::vector<double> listBandwidths(const int direction, const size_t channel) const override;

    // clocking and time
    std::vector<std::string> listClockSources() const override;
    void setClockSource(const std::string &source) override;
    std::string getClockSource() const override;
    std::vector<std::string> listTimeSources() const override;
    void setTimeSource(const std::string &source) override;
    std::string getTimeSource() const override;
    bool hasHardwareTime(const std::string &what) const override;
    long long getHardwareTime(const std::string &what) const override;
    void setHardwareTime(const long long timeNs, const std::string &what) override;

    // sensors
    std::vector<std::string> listSensors() const override;
    SoapySDR::ArgInfo getSensorInfo(const std::string &key) const override;
    std::string readSensor(const std::string &key) const override;

    // settings
    SoapySDR::ArgInfoList getSettingInfo() const override;
    void writeSetting(const std::string &key, const std::string &value) override;
    std::string readSetting(const std::string &key) const override;

    // registers (debug)
    std::vector<std::string> listRegisterInterfaces() const override;
    void writeRegister(const std::string &name, const unsigned addr, const unsigned value) override;
    unsigned readRegister(const std::string &name, const unsigned addr) const override;

private:
    struct StreamHandle;
    void refreshProfile();
    static unsigned popcount(uint32_t v) { return unsigned(__builtin_popcount(v)); }
    void checkChannel(const int direction, const size_t channel) const;
    uint32_t trackBit(const int direction, const size_t channel, bool iq) const;
    uint32_t orxInput() const; // ORx input feeding RX channel 0
    void setTrack(uint32_t bit, bool on);
    void burstLoadFile(const std::string &path);
    void burstCaptureFile(const std::string &path);
    std::vector<size_t> parseChannels(const std::string &s) const;

    mutable std::recursive_mutex mu_;
    std::unique_ptr<kc705::Device> dev_;
    std::unique_ptr<kc705::BurstManager> burst_;
    kc705::Ranges ranges_;
    size_t numOrx_ = 1; // SYS.CAPS.NUM_ORX: ORx streams (1 on the AD9378-2)
    std::vector<kc705::ProfileInfo> profiles_;
    kc705::ProfileInfo active_;
    kc705::UseCaseInfo useCase_;
    kc705::LinkInfo link_; // host link capacity, limits continuous streaming (not DDR3 bursts)
    // Highest host rate (profile rate / 2^n, FPGA interpolation / decimation) that streams in sc16 for both
    // directions of use case u; 0 when none fits (DDR3 burst only).
    double maxHostRate(double profileRate, const kc705::UseCaseInfo &u) const;
    std::string rateLabel(double profileRate, const kc705::UseCaseInfo &u) const; // "", " (stream <= x MSPS)", ...
    std::string streamRates() const; // read-only setting stream_rates
    unsigned maxLog2() const;        // 3 with the FPGA resampler, else 0
    unsigned &log2For(int direction) { return direction == SOAPY_SDR_TX ? txLog2_ : rxLog2_; }
    unsigned log2For(int direction) const { return direction == SOAPY_SDR_TX ? txLog2_ : rxLog2_; }
    double hostRate(int direction) const { return rate_ / double(1u << log2For(direction)); }
    std::vector<std::string> useCases_;
    double rate_ = 0; // profile (converter / JESD) rate; hardware time ticks run at this rate
    unsigned txLog2_ = 0, rxLog2_ = 0; // FPGA Tx interpolation / ORx decimation, host rate = rate_ / 2^n
    uint8_t wireFormat_ = 0;
    std::string clockSource_ = "internal", timeSource_ = "internal";
    StreamHandle *rxStream_ = nullptr;
    StreamHandle *txStream_ = nullptr;

    // burst settings
    std::vector<size_t> burstChans_{0, 1};
    uint32_t burstRepeat_ = 1;
    size_t burstCaptureLen_ = 0;
    std::string rxMode_ = "iq";
};
