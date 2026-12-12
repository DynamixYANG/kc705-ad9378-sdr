#include "kc705/RpcClient.hpp"

#include <chrono>
#include <cstdio>
#include <random>
#include <thread>

#include "kc705/kc705_rpc.h"

namespace kc705 {

using Clock = std::chrono::steady_clock;

std::string rpcStatusName(uint32_t st)
{
    switch (st) {
    case KC705_RPC_ST_OK: return "OK";
    case KC705_RPC_ST_JOB_STARTED: return "JOB_STARTED";
    case KC705_RPC_ST_BUSY: return "BUSY";
    case KC705_RPC_ST_BAD_OPCODE: return "BAD_OPCODE";
    case KC705_RPC_ST_BAD_ARG: return "BAD_ARG";
    case KC705_RPC_ST_NOT_READY: return "NOT_READY";
    case KC705_RPC_ST_HW_ERROR: return "HW_ERROR";
    case KC705_RPC_ST_NOT_SUPPORTED: return "NOT_SUPPORTED";
    case KC705_RPC_ST_TIMEOUT: return "TIMEOUT";
    case KC705_RPC_ST_NOT_FOUND: return "NOT_FOUND";
    default: return "status " + std::to_string(st);
    }
}

std::string stepName(uint32_t s)
{
    static const char *names[] = {"NONE",      "CLOCKS",     "TALISE_INIT", "ARM_LOAD",   "RF_PLL",
                                  "INIT_CALS", "JESD_LINK",  "LINK_CHECK",  "TRACK_CALS", "READY"};
    return s < 10 ? names[s] : "STEP" + std::to_string(s);
}

RpcClient::RpcClient(Transport &t) : t_(t)
{
    std::random_device rd;
    seq_ = uint16_t(rd());
    do token_ = rd();
    while (token_ == 0);
}

void RpcClient::lock()
{
    // Advisory lock shared by all hosts/transports. A holder that died keeps it; steal after 1 s.
    const auto deadline = Clock::now() + std::chrono::seconds(1);
    for (;;) {
        uint32_t cur = t_.read32(KC705_MBOX_LOCK);
        if (cur == token_) return;
        if (cur == 0 || Clock::now() > deadline) {
            t_.write32(KC705_MBOX_LOCK, token_);
            if (t_.read32(KC705_MBOX_LOCK) == token_) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void RpcClient::unlock()
{
    if (t_.read32(KC705_MBOX_LOCK) == token_) t_.write32(KC705_MBOX_LOCK, 0);
}

RpcReply RpcClient::call(uint16_t op, const std::vector<uint32_t> &args, double timeoutS)
{
    std::lock_guard<std::recursive_mutex> g(mu_);
    if (args.size() > KC705_RPC_MAX_ARGS) throw Error("RPC: too many arguments");
    lock();
    struct Unlock {
        RpcClient *c;
        ~Unlock()
        {
            try {
                c->unlock();
            } catch (...) {
            }
        }
    } unlocker{this};

    const uint16_t seq = ++seq_ & KC705_MBOX_DOORBELL_SEQ_MASK;
    std::vector<uint32_t> req;
    req.reserve(args.size() + 2);
    req.push_back(kc705_rpc_hdr(seq, op));
    req.push_back(uint32_t(args.size()));
    req.insert(req.end(), args.begin(), args.end());
    t_.writeBlock(KC705_MBOX_REQ_BUF, req.data(), req.size());
    t_.write32(KC705_MBOX_RESP_STATUS, 0); // drop a stale DONE left by an earlier client (we hold the lock)
    t_.write32(KC705_MBOX_DOORBELL, KC705_MBOX_DOORBELL_GO_MASK | seq);

    const auto start = Clock::now();
    const auto deadline = start + std::chrono::duration<double>(timeoutS);
    for (unsigned spins = 0;; spins++) {
        uint32_t st = t_.read32(KC705_MBOX_RESP_STATUS);
        if ((st & KC705_MBOX_RESP_STATUS_DONE_MASK) && (st & KC705_MBOX_RESP_STATUS_SEQ_MASK) == seq) break;
        if (Clock::now() > deadline)
            throw RpcError(op, KC705_RPC_ST_TIMEOUT, 0, "RPC op 0x" + std::to_string(op) + ": no response from kc705-cfgd");
        if (spins > 100) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }

    uint32_t hdr[2];
    t_.readBlock(KC705_MBOX_RESP_BUF, hdr, 2);
    RpcReply r;
    r.status = kc705_rpc_hdr_code(hdr[0]);
    uint32_t n = hdr[1] > KC705_RPC_MAX_REPLY ? KC705_RPC_MAX_REPLY : hdr[1];
    r.words.resize(n);
    if (n) t_.readBlock(KC705_MBOX_RESP_WORD(2), r.words.data(), n);
    if (kc705_rpc_hdr_seq(hdr[0]) != seq) throw Error("RPC: response sequence mismatch");
    if (r.status != KC705_RPC_ST_OK && r.status != KC705_RPC_ST_JOB_STARTED) {
        uint32_t code = (r.status == KC705_RPC_ST_HW_ERROR && !r.words.empty()) ? r.words[0] : 0;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "RPC op 0x%04x failed: %s", op, rpcStatusName(r.status).c_str());
        std::string msg = buf;
        if (code) msg += " (code " + std::to_string(code) + ")";
        throw RpcError(op, r.status, code, msg);
    }
    return r;
}

void RpcClient::waitJob(uint32_t jobId, double timeoutS, const std::function<void(uint32_t)> &progress)
{
    const auto deadline = Clock::now() + std::chrono::duration<double>(timeoutS);
    uint32_t lastStep = ~0u;
    for (;;) {
        RpcReply r = call(KC705_OP_JOB_STATUS, {jobId}, 5.0); // firmware answers from inside long steps, allow slack
        uint32_t state = r.words.size() > 0 ? r.words[0] : KC705_JOB_FAILED;
        uint32_t step = r.words.size() > 1 ? r.words[1] : 0;
        uint32_t err = r.words.size() > 2 ? r.words[2] : 0;
        if (progress && step != lastStep) progress(step);
        lastStep = step;
        if (state == KC705_JOB_DONE) return;
        if (state == KC705_JOB_FAILED)
            throw RpcError(KC705_OP_JOB_STATUS, KC705_RPC_ST_HW_ERROR, err,
                           "job " + std::to_string(jobId) + " failed" + (step ? " at step " + stepName(step) : std::string()) +
                               ": " + ((err & 0x8000) ? rpcStatusName(err & 0x7FFF) : "hardware error code " + std::to_string(err)));
        if (Clock::now() > deadline) throw RpcError(KC705_OP_JOB_STATUS, KC705_RPC_ST_TIMEOUT, 0, "job timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void RpcClient::callJob(uint16_t op, const std::vector<uint32_t> &args, double timeoutS,
                        const std::function<void(uint32_t)> &progress)
{
    RpcReply r = call(op, args);
    if (r.status != KC705_RPC_ST_JOB_STARTED || r.words.empty()) throw Error("RPC: expected a job");
    waitJob(r.words[0], timeoutS, progress);
}

void RpcClient::putStr(std::vector<uint32_t> &args, const std::string &s)
{
    uint32_t w[KC705_RPC_STR32_WORDS];
    kc705_rpc_put_str32(w, s.c_str());
    args.insert(args.end(), w, w + KC705_RPC_STR32_WORDS);
}

std::string RpcClient::getStr(const std::vector<uint32_t> &w, size_t at)
{
    if (w.size() < at + KC705_RPC_STR32_WORDS) return {};
    char buf[32];
    kc705_rpc_get_str32(w.data() + at, buf);
    return buf;
}

static uint32_t at(const RpcReply &r, size_t i)
{
    if (i >= r.words.size()) throw Error("RPC: short reply");
    return r.words[i];
}

RadioStatus RpcClient::status()
{
    RpcReply r = call(KC705_OP_STATUS);
    RadioStatus s;
    s.step = at(r, 0);
    s.ready = at(r, 1);
    s.errStep = at(r, 2);
    s.errCode = at(r, 3);
    s.loLockedMask = at(r, 4);
    s.jesdFlags = at(r, 5);
    s.tempMdegc = int32_t(at(r, 6));
    return s;
}

std::vector<uint32_t> RpcClient::version() { return call(KC705_OP_VERSION).words; }

void RpcClient::init(const std::string &profile, double timeoutS, const std::function<void(uint32_t)> &progress)
{
    std::vector<uint32_t> a;
    putStr(a, profile);
    callJob(KC705_OP_INIT, a, timeoutS, progress);
}

void RpcClient::setLo(uint32_t which, uint64_t hz) { call(KC705_OP_SET_LO, {which, uint32_t(hz), uint32_t(hz >> 32)}); }

uint64_t RpcClient::getLo(uint32_t which)
{
    RpcReply r = call(KC705_OP_GET_LO, {which});
    return uint64_t(at(r, 0)) | (uint64_t(at(r, 1)) << 32);
}

void RpcClient::setTxAtten(uint32_t chan, uint32_t mdb) { call(KC705_OP_SET_TX_ATTEN, {chan, mdb}); }
uint32_t RpcClient::getTxAtten(uint32_t chan) { return at(call(KC705_OP_GET_TX_ATTEN, {chan}), 0); }
void RpcClient::setOrxGainIndex(uint32_t chan, uint32_t index) { call(KC705_OP_SET_ORX_GAIN, {chan, index}); }

std::pair<uint32_t, int32_t> RpcClient::getOrxGain(uint32_t chan)
{
    RpcReply r = call(KC705_OP_GET_ORX_GAIN, {chan});
    return {at(r, 0), int32_t(at(r, 1))};
}

void RpcClient::orxSelect(uint32_t input, double timeoutS, const std::function<void(uint32_t)> &progress)
{
    callJob(KC705_OP_ORX_SELECT, {input}, timeoutS, progress);
}

std::pair<uint32_t, bool> RpcClient::orxInput()
{
    RpcReply r = call(KC705_OP_ORX_INPUT);
    return {at(r, 0), at(r, 1) != 0};
}

std::vector<std::string> RpcClient::useCaseList()
{
    RpcReply r = call(KC705_OP_USE_CASE_LIST);
    std::vector<std::string> out;
    uint32_t n = at(r, 0);
    for (uint32_t i = 0; i < n; i++) out.push_back(getStr(r.words, 1 + 8 * i));
    return out;
}

UseCaseInfo RpcClient::useCaseInfo(const std::string &name)
{
    std::vector<uint32_t> a;
    putStr(a, name);
    RpcReply r = call(KC705_OP_USE_CASE_INFO, a);
    UseCaseInfo u;
    u.name = getStr(r.words, 0);
    u.txMask = at(r, 8);
    u.orxEnable = at(r, 9) != 0;
    u.orxLo = at(r, 10);
    u.initCals = at(r, 11);
    u.trackCals = at(r, 12);
    u.profile = getStr(r.words, 13);
    return u;
}

void RpcClient::useCaseSet(const std::string &name, const std::string &profile, double timeoutS,
                           const std::function<void(uint32_t)> &progress)
{
    std::vector<uint32_t> a;
    putStr(a, name);
    putStr(a, profile);
    callJob(KC705_OP_USE_CASE_SET, a, timeoutS, progress);
}

Ranges RpcClient::ranges()
{
    RpcReply r = call(KC705_OP_GET_RANGES);
    Ranges g;
    g.txAttenMinMdb = at(r, 0);
    g.txAttenMaxMdb = at(r, 1);
    g.txAttenStepMdb = at(r, 2);
    g.orxIndexMin = at(r, 3);
    g.orxIndexMax = at(r, 4);
    g.orxGainMinMdb = int32_t(at(r, 5));
    g.orxGainMaxMdb = int32_t(at(r, 6));
    g.loMinHz = uint64_t(at(r, 7)) | (uint64_t(at(r, 8)) << 32);
    g.loMaxHz = uint64_t(at(r, 9)) | (uint64_t(at(r, 10)) << 32);
    return g;
}

std::vector<std::string> RpcClient::profileList()
{
    RpcReply r = call(KC705_OP_PROFILE_LIST);
    std::vector<std::string> out;
    uint32_t n = at(r, 0);
    for (uint32_t i = 0; i < n; i++) out.push_back(getStr(r.words, 1 + 8 * i));
    return out;
}

ProfileInfo RpcClient::profileInfo(const std::string &name)
{
    std::vector<uint32_t> a;
    putStr(a, name);
    RpcReply r = call(KC705_OP_PROFILE_INFO, a);
    ProfileInfo p;
    p.name = getStr(r.words, 0);
    p.sampleRate = at(r, 8);
    p.txBw = at(r, 9);
    p.orxBw = at(r, 10);
    p.laneRateKhz = at(r, 11);
    return p;
}

void RpcClient::profileLoad(const std::string &name, double timeoutS, const std::function<void(uint32_t)> &progress)
{
    std::vector<uint32_t> a;
    putStr(a, name);
    callJob(KC705_OP_PROFILE_LOAD, a, timeoutS, progress);
}

uint32_t RpcClient::trackCalEnable(uint32_t mask) { return at(call(KC705_OP_TRACK_CAL_ENABLE, {mask}), 0); }
uint32_t RpcClient::trackCalGet() { return at(call(KC705_OP_TRACK_CAL_GET), 0); }
int32_t RpcClient::temperatureMdegc() { return int32_t(at(call(KC705_OP_TEMPERATURE), 0)); }

} // namespace kc705
