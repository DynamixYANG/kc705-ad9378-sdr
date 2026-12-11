// Client for the kc705-cfgd RPC over the mailbox registers. Transport independent.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "kc705/Transport.hpp"

namespace kc705 {

class RpcError : public Error {
public:
    RpcError(uint16_t op, uint32_t status, uint32_t code, const std::string &msg)
        : Error(msg), op(op), status(status), code(code)
    {
    }
    uint16_t op;
    uint32_t status; // KC705_RPC_ST_*
    uint32_t code;   // hardware error code for HW_ERROR, job error code for failed jobs
};

struct RpcReply {
    uint32_t status = 0;
    std::vector<uint32_t> words;
};

struct ProfileInfo {
    std::string name;
    uint32_t sampleRate = 0, txBw = 0, orxBw = 0, laneRateKhz = 0;
};

// Use case preset (USE_CASE_INFO)
struct UseCaseInfo {
    std::string name, profile;          // profile = recommended profile
    uint32_t txMask = 0;                // bit0 Tx1, bit1 Tx2
    bool orxEnable = false;
    uint32_t orxLo = 0;                 // KC705_LO_RF_PLL or KC705_LO_AUX_LO
    uint32_t initCals = 0, trackCals = 0;
};

struct Ranges {
    uint32_t txAttenMinMdb = 0, txAttenMaxMdb = 0, txAttenStepMdb = 0;
    uint32_t orxIndexMin = 0, orxIndexMax = 0;
    int32_t orxGainMinMdb = 0, orxGainMaxMdb = 0;
    uint64_t loMinHz = 0, loMaxHz = 0;
};

struct RadioStatus {
    uint32_t step = 0, ready = 0, errStep = 0, errCode = 0, loLockedMask = 0, jesdFlags = 0;
    int32_t tempMdegc = 0;
};

std::string rpcStatusName(uint32_t status);
std::string stepName(uint32_t step);

class RpcClient {
public:
    explicit RpcClient(Transport &t);

    // Raw call. Throws RpcError unless status is OK or JOB_STARTED.
    RpcReply call(uint16_t op, const std::vector<uint32_t> &args = {}, double timeoutS = 2.0);
    // Wait for a job; throws RpcError if it fails or times out. progress(step) is called when the step changes.
    void waitJob(uint32_t jobId, double timeoutS, const std::function<void(uint32_t)> &progress = {});
    // Call an op that starts a job and wait for it.
    void callJob(uint16_t op, const std::vector<uint32_t> &args, double timeoutS,
                 const std::function<void(uint32_t)> &progress = {});

    static void putStr(std::vector<uint32_t> &args, const std::string &s);
    static std::string getStr(const std::vector<uint32_t> &w, size_t at);

    // typed helpers
    RadioStatus status();
    std::vector<uint32_t> version(); // fw, api, arm, stream
    void init(const std::string &profile = "", double timeoutS = 120.0, const std::function<void(uint32_t)> &progress = {});
    void setLo(uint32_t which, uint64_t hz);
    uint64_t getLo(uint32_t which);
    void setTxAtten(uint32_t chan, uint32_t mdb);
    uint32_t getTxAtten(uint32_t chan);
    void setOrxGainIndex(uint32_t chan, uint32_t index);
    std::pair<uint32_t, int32_t> getOrxGain(uint32_t chan); // index, mdB
    // AD9378-2: one ORx path fed from ORx1 (0) or ORx2 (1). May re-initialise the radio (wide ORx profiles).
    void orxSelect(uint32_t input, double timeoutS = 120.0, const std::function<void(uint32_t)> &progress = {});
    std::pair<uint32_t, bool> orxInput(); // input, can switch without re-init
    // Use case presets. useCaseSet re-initialises the radio when it is up; empty profile = preset's profile.
    std::vector<std::string> useCaseList();
    UseCaseInfo useCaseInfo(const std::string &name = "");
    void useCaseSet(const std::string &name, const std::string &profile = "", double timeoutS = 120.0,
                    const std::function<void(uint32_t)> &progress = {});
    Ranges ranges();
    std::vector<std::string> profileList();
    ProfileInfo profileInfo(const std::string &name = "");
    void profileLoad(const std::string &name, double timeoutS = 120.0, const std::function<void(uint32_t)> &progress = {});
    uint32_t trackCalEnable(uint32_t mask);
    uint32_t trackCalGet();
    int32_t temperatureMdegc();

private:
    void lock();
    void unlock();

    Transport &t_;
    std::recursive_mutex mu_;
    uint16_t seq_;
    uint32_t token_;
};

} // namespace kc705
