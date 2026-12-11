#include <gtest/gtest.h>

#include <SoapySDR/Device.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Modules.hpp>
#include <SoapySDR/Time.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <fstream>

namespace {
struct Soapy : public ::testing::Test {
    static void SetUpTestSuite() { SoapySDR::loadModule(KC705_MODULE_PATH); }
    SoapySDR::Device *dev = nullptr;
    void SetUp() override { dev = SoapySDR::Device::make("driver=kc705,transport=mock,realtime=0"); }
    void TearDown() override { SoapySDR::Device::unmake(dev); }
};
} // namespace

TEST_F(Soapy, Identity)
{
    ASSERT_NE(dev, nullptr);
    EXPECT_EQ(dev->getDriverKey(), "kc705");
    EXPECT_EQ(dev->getNumChannels(SOAPY_SDR_RX), 1u); // AD9378-2: one ORx path
    EXPECT_EQ(dev->getNumChannels(SOAPY_SDR_TX), 2u);
    auto hw = dev->getHardwareInfo();
    EXPECT_EQ(hw["transport"], "mock");
    EXPECT_EQ(hw["talise_api"], "0.0.0.0"); // the simulator reports no Talise API
    EXPECT_EQ(dev->readSensor("radio_state"), "READY");
    EXPECT_EQ(dev->readSensor("jesd_rx_lock"), "true");
}

TEST_F(Soapy, TuneGainRate)
{
    dev->setFrequency(SOAPY_SDR_RX, 0, 1.8e9);
    EXPECT_DOUBLE_EQ(dev->getFrequency(SOAPY_SDR_TX, 1), 1.8e9); // shared LO
    dev->setGain(SOAPY_SDR_TX, 0, -10.03);
    EXPECT_NEAR(dev->getGain(SOAPY_SDR_TX, 0), -10.05, 1e-9);
    auto r = dev->getGainRange(SOAPY_SDR_TX, 0);
    EXPECT_NEAR(r.minimum(), -41.95, 1e-9);
    EXPECT_NEAR(r.maximum(), 0, 1e-9);
    // ORx gain and IQ tracking follow the selected ORx input (the RX antenna)
    dev->setAntenna(SOAPY_SDR_RX, 0, "ORX2");
    dev->setGain(SOAPY_SDR_RX, 0, -6.2);
    EXPECT_NEAR(dev->getGain(SOAPY_SDR_RX, 0), -6.0, 1e-9);
    dev->setIQBalanceMode(SOAPY_SDR_RX, 0, false); // ORx2 QEC tracking off
    EXPECT_FALSE(dev->getIQBalanceMode(SOAPY_SDR_RX, 0));
    dev->setAntenna(SOAPY_SDR_RX, 0, "ORX1");
    EXPECT_NEAR(dev->getGain(SOAPY_SDR_RX, 0), 0.0, 1e-9);
    EXPECT_TRUE(dev->getIQBalanceMode(SOAPY_SDR_RX, 0));
    EXPECT_THROW(dev->setGain(SOAPY_SDR_RX, 1, 0.0), std::exception);
    auto rates = dev->listSampleRates(SOAPY_SDR_RX, 0);
    EXPECT_EQ(rates.size(), 9u); // 3 profile rates x FPGA factors 1, 2, 4, 8 (overlapping)
    EXPECT_DOUBLE_EQ(dev->getSampleRate(SOAPY_SDR_RX, 0), 245.76e6);
    EXPECT_DOUBLE_EQ(dev->getBandwidth(SOAPY_SDR_RX, 0), 200e6);
    dev->setSampleRate(SOAPY_SDR_RX, 0, 491.52e6);
    EXPECT_DOUBLE_EQ(dev->getSampleRate(SOAPY_SDR_TX, 0), 491.52e6);
    EXPECT_EQ(dev->readSetting("profile"), "tx491_orx491");
    EXPECT_DOUBLE_EQ(dev->getBandwidth(SOAPY_SDR_RX, 0), 450e6);
    EXPECT_THROW(dev->setSampleRate(SOAPY_SDR_RX, 0, 10e6), std::exception);
    EXPECT_TRUE(dev->getDCOffsetMode(SOAPY_SDR_TX, 0));
}

TEST_F(Soapy, HardwareTime)
{
    dev->setHardwareTime(1000000000LL); // 1 s
    long long t = dev->getHardwareTime();
    EXPECT_NEAR(double(t), 1e9, 1e3);
}

TEST_F(Soapy, StreamCf32WithTone)
{
    dev->setFrequency(SOAPY_SDR_RX, 0, 2.4e9); // tone at +250 kHz
    auto *s = dev->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, {0});
    ASSERT_EQ(dev->activateStream(s), 0);
    std::vector<std::complex<float>> buf(4096);
    void *b[1] = {buf.data()};
    int flags;
    long long timeNs;
    int n = dev->readStream(s, b, buf.size(), flags, timeNs, 100000);
    ASSERT_GT(n, 1000);
    EXPECT_TRUE(flags & SOAPY_SDR_HAS_TIME);
    // tone frequency from phase increments: 250 kHz at 245.76 MSPS
    double dph = 0;
    for (int i = 1; i < n; i++) dph += std::arg(buf[size_t(i)] * std::conj(buf[size_t(i) - 1]));
    double f = dph / (n - 1) / (2 * M_PI) * 245.76e6;
    EXPECT_NEAR(f, 250e3, 100);
    dev->deactivateStream(s);
    dev->closeStream(s);
}

TEST_F(Soapy, TimedTxEndBurstStatus)
{
    EXPECT_THROW(dev->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0, 1}), std::exception); // one ORx stream
    auto *rx = dev->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0});
    auto *tx = dev->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0});
    EXPECT_THROW(dev->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {1}), std::exception); // one Tx stream only
    dev->activateStream(rx);
    dev->activateStream(tx);
    std::vector<int16_t> w(2 * 1000, 500);
    const void *wb[1] = {w.data()};
    int flags = SOAPY_SDR_HAS_TIME | SOAPY_SDR_END_BURST;
    long long when = dev->getHardwareTime() + 100000; // +100 us
    EXPECT_EQ(dev->writeStream(tx, wb, 1000, flags, when, 100000), 1000);
    std::vector<int16_t> a(2 * 8192);
    void *rb[1] = {a.data()};
    long long tns;
    for (int i = 0; i < 40; i++) dev->readStream(rx, rb, 8192, flags, tns, 100000);
    size_t mask;
    EXPECT_EQ(dev->readStreamStatus(tx, mask, flags, tns, 100000), 0);
    EXPECT_TRUE(flags & SOAPY_SDR_END_BURST);
    dev->closeStream(tx);
    dev->closeStream(rx);
}

TEST_F(Soapy, BurstSettingsWithFiles)
{
    char path[] = "/tmp/kc705wfXXXXXX";
    int fd = mkstemp(path);
    close(fd);
    std::string wf = std::string(path) + ".cs16", cap = std::string(path) + "_cap.cs16";
    {
        std::ofstream f(wf, std::ios::binary);
        for (int t = 0; t < 1000; t++)
            for (int c = 0; c < 2; c++) {
                int16_t iq[2] = {int16_t(t + c * 10000), int16_t(-t)};
                f.write(reinterpret_cast<char *>(iq), 4);
            }
    }
    dev->writeSetting("orx_source", "loopback");
    dev->writeSetting("burst_load", wf);
    dev->writeSetting("burst_capture_len", "1000");
    dev->writeSetting("burst_trigger", "now");
    EXPECT_EQ(dev->readSetting("burst_status"), "done");
    dev->writeSetting("burst_capture", cap);
    std::ifstream f(cap, std::ios::binary);
    // one ORx stream: the digital loopback captures Tx1 only
    std::vector<int16_t> d(2000);
    f.read(reinterpret_cast<char *>(d.data()), 4000);
    ASSERT_EQ(f.gcount(), 4000);
    for (int t = 0; t < 1000; t++) {
        ASSERT_EQ(d[size_t(2 * t)], t);
        ASSERT_EQ(d[size_t(2 * t + 1)], -t);
    }
    std::remove(path);
    std::remove(wf.c_str());
    std::remove(cap.c_str());
}

TEST_F(Soapy, OrxInputAntenna)
{
    auto ants = dev->listAntennas(SOAPY_SDR_RX, 0);
    ASSERT_EQ(ants.size(), 2u);
    EXPECT_EQ(dev->getAntenna(SOAPY_SDR_RX, 0), "ORX1");
    EXPECT_THROW(dev->setAntenna(SOAPY_SDR_RX, 0, "RX1"), std::exception);
    dev->setSampleRate(SOAPY_SDR_RX, 0, 491.52e6);
    auto *rx = dev->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0});
    // 450 MHz ORx: the input is fixed at init, switching would re-initialise the radio under the stream
    EXPECT_THROW(dev->setAntenna(SOAPY_SDR_RX, 0, "ORX2"), std::exception);
    dev->closeStream(rx);
    dev->setAntenna(SOAPY_SDR_RX, 0, "ORX2");
    EXPECT_EQ(dev->getAntenna(SOAPY_SDR_RX, 0), "ORX2");
    EXPECT_EQ(dev->readSetting("profile"), "tx491_orx491");
}

TEST_F(Soapy, SpectrumModeNeedsImage) { EXPECT_THROW(dev->writeSetting("rx_mode", "spectrum"), std::exception); }

TEST_F(Soapy, UseCaseSetting)
{
    bool found = false;
    for (const auto &a : dev->getSettingInfo())
        if (a.key == "use_case") {
            found = true;
            EXPECT_EQ(a.options.size(), 5u); // shown as a drop-down by Soapy GUIs
            EXPECT_EQ(a.value, "dpd_2t1r");
        }
    EXPECT_TRUE(found);
    EXPECT_EQ(dev->getHardwareInfo()["use_case"], "dpd_2t1r");

    // separate ORx LO: RX tunes the AUX PLL, TX the RF PLL
    dev->writeSetting("use_case", "fdd_2t1r_split");
    EXPECT_EQ(dev->readSetting("use_case"), "fdd_2t1r_split");
    dev->setFrequency(SOAPY_SDR_TX, 0, 2140e6);
    dev->setFrequency(SOAPY_SDR_RX, 0, 1950e6);
    EXPECT_EQ(dev->getFrequency(SOAPY_SDR_TX, 0), 2140e6);
    EXPECT_EQ(dev->getFrequency(SOAPY_SDR_RX, 0), 1950e6);

    dev->writeSetting("use_case", "tx_only");
    EXPECT_THROW(dev->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0}), std::exception);
    EXPECT_THROW(dev->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0, 1}), std::exception);
    auto *tx = dev->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0});
    EXPECT_THROW(dev->writeSetting("use_case", "lp_1t1r"), std::exception); // streams open
    dev->closeStream(tx);
    dev->writeSetting("use_case", "lp_1t1r");
    EXPECT_EQ(dev->readSetting("profile"), "tx245_orx245");
}

TEST(SoapyLink, LimitsStreamsToTheHostLink)
{
    SoapySDR::loadModule(KC705_MODULE_PATH);
    // PCIe Gen2 x4: 1.6 GB/s per direction
    auto *d = SoapySDR::Device::make("driver=kc705,transport=mock,realtime=0,link=pcie:2:4");
    EXPECT_EQ(d->getHardwareInfo()["link"], "PCIe Gen2 x4 (set by link=)");
    EXPECT_EQ(d->readSensor("link_capacity"), "1600");
    // 2 Tx at 245.76 MSPS: sc16 needs 1.97 GB/s, so the Tx host rate must be decimated by 2 in the FPGA
    EXPECT_EQ(d->readSetting("stream_rates"), "tx 122.88,61.44,30.72; orx 245.76,122.88,61.44,30.72");
    EXPECT_THROW(d->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0, 1}), std::exception);
    try {
        d->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0, 1});
    } catch (const std::exception &e) {
        EXPECT_NE(std::string(e.what()).find("122.88 MSPS (FPGA interpolation by 2)"), std::string::npos) << e.what();
    }
    d->setSampleRate(SOAPY_SDR_TX, 0, 122.88e6);
    EXPECT_DOUBLE_EQ(d->getSampleRate(SOAPY_SDR_TX, 0), 122.88e6);
    EXPECT_DOUBLE_EQ(d->getSampleRate(SOAPY_SDR_RX, 0), 245.76e6); // per direction
    EXPECT_EQ(d->readSetting("profile"), "tx245_orx245");           // no re-link: same profile, FPGA x2
    EXPECT_LE(d->getBandwidth(SOAPY_SDR_TX, 0), 0.8 * 122.88e6 + 1);
    auto *tx = d->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0, 1}); // sc16 kept
    d->closeStream(tx);
    // sc12 stays an explicit user choice
    d->setSampleRate(SOAPY_SDR_TX, 0, 245.76e6);
    tx = d->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CS16, {0, 1}, {{"wire_format", "sc12"}});
    d->closeStream(tx);
    bool labelled = false;
    for (const auto &a : d->getSettingInfo())
        if (a.key == "profile")
            for (const auto &n : a.optionNames) labelled |= n == "tx491_orx491 (stream <= 122.88 MSPS)";
    EXPECT_TRUE(labelled);
    // 491.52 MSPS is in the list, and its /8 rate pulls in that profile only when no lower factor fits
    const auto rates = d->listSampleRates(SOAPY_SDR_RX, 0);
    EXPECT_NE(std::find(rates.begin(), rates.end(), 491.52e6), rates.end());
    EXPECT_NE(std::find(rates.begin(), rates.end(), 30.72e6), rates.end());
    d->setSampleRate(SOAPY_SDR_RX, 0, 491.52e6);
    EXPECT_EQ(d->readSetting("profile"), "tx491_orx491");
    EXPECT_THROW(d->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0}), std::exception); // 1.97 GB/s
    d->setSampleRate(SOAPY_SDR_RX, 0, 245.76e6); // now /2 of the loaded profile, no re-link
    EXPECT_EQ(d->readSetting("profile"), "tx491_orx491");
    auto *rx = d->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0});
    d->closeStream(rx);
    SoapySDR::Device::unmake(d);

    d = SoapySDR::Device::make("driver=kc705,transport=mock,realtime=0,link=sfp:10000");
    d->writeSetting("use_case", "lp_1t1r");
    EXPECT_EQ(d->readSetting("stream_rates"), "tx 245.76,122.88,61.44,30.72; orx 245.76,122.88,61.44,30.72");
    SoapySDR::Device::unmake(d);
}

TEST(SoapyResample, DecimatedRxTimestampsAdvanceInProfileTicks)
{
    SoapySDR::loadModule(KC705_MODULE_PATH);
    auto *d = SoapySDR::Device::make("driver=kc705,transport=mock,realtime=0");
    d->setSampleRate(SOAPY_SDR_RX, 0, d->getSampleRate(SOAPY_SDR_RX, 0) / 4);
    const double fs = d->getSampleRate(SOAPY_SDR_RX, 0);
    auto *rx = d->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0});
    d->activateStream(rx);
    std::vector<int16_t> buf(2 * 4096);
    void *bufs[] = {buf.data()};
    int flags = 0;
    long long t0 = 0, t1 = 0;
    int n = 0;
    for (int i = 0; i < 50 && n <= 0; i++) n = d->readStream(rx, bufs, 1024, flags, t0, 100000);
    ASSERT_GT(n, 0);
    int m = 0;
    for (int i = 0; i < 50 && m <= 0; i++) m = d->readStream(rx, bufs, 1024, flags, t1, 100000);
    ASSERT_GT(m, 0);
    // consecutive reads: the second starts n host samples (= 4n profile ticks) later
    EXPECT_NEAR(double(t1 - t0), n * 1e9 / fs, 2.0);
    d->deactivateStream(rx);
    d->closeStream(rx);
    SoapySDR::Device::unmake(d);
}
