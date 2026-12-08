#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Registry.hpp>

#include "KC705Device.hpp"

static std::vector<SoapySDR::Kwargs> findKC705(const SoapySDR::Kwargs &args)
{
    std::vector<SoapySDR::Kwargs> out;
    try {
        for (const auto &a : kc705::Device::find(kc705::Args(args.begin(), args.end()))) {
            SoapySDR::Kwargs k(a.begin(), a.end());
            k["driver"] = "kc705";
            if (args.count("serial") && args.at("serial") != k["serial"]) continue;
            out.push_back(k);
        }
    } catch (const std::exception &e) {
        SoapySDR::logf(SOAPY_SDR_DEBUG, "KC705 discovery: %s", e.what());
    }
    return out;
}

static SoapySDR::Device *makeKC705(const SoapySDR::Kwargs &args) { return new KC705Device(args); }

static SoapySDR::Registry registerKC705("kc705", &findKC705, &makeKC705, SOAPY_SDR_ABI_VERSION);
