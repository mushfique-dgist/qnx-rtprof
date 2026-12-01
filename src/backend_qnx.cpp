#ifdef __QNX__

#include "rtprof/ipc_backend.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <memory>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <vector>

#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/netmgr.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include <sys/syspage.h>
#include <unistd.h>

namespace rtprof {

namespace {

constexpr std::int8_t kPulseCodeWarmup = _PULSE_CODE_MINAVAIL + 0;
constexpr std::int8_t kPulseCodePing = _PULSE_CODE_MINAVAIL + 1;
constexpr std::int8_t kPulseCodeStop = _PULSE_CODE_MINAVAIL + 2;

struct PingMsg {
    struct _pulse hdr;
    std::uint64_t seq;
    std::uint64_t send_cycles;
    std::uint8_t payload[4096];
};

inline std::uint64_t cycles_to_ns(std::uint64_t cycles, std::uint64_t cps) noexcept {
    if (cps == 0) return cycles;
    const __uint128_t num = static_cast<__uint128_t>(cycles) * 1000000000ULL;
    return static_cast<std::uint64_t>(num / cps);
}

void set_thread_prio(int prio) {
    struct sched_param sp{};
    sp.sched_priority = prio;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

struct ServerCtx {
    int chid{-1};
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> pulses_done{0};
    std::uint64_t cps{1};
    HdrHistogram* pulse_hist{nullptr};
};

void* msg_server_thread(void* arg) {
    auto* ctx = static_cast<ServerCtx*>(arg);
    PingMsg msg{};
    while (!ctx->stop.load(std::memory_order_relaxed)) {
        struct _msg_info info{};
        const int rcvid = MsgReceive(ctx->chid, &msg, sizeof(msg), &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            break;
        }
        if (rcvid == 0) {
            if (msg.hdr.code == kPulseCodeStop) {
                break;
            }
            if (msg.hdr.code == kPulseCodeWarmup) {
                ctx->pulses_done.fetch_add(1, std::memory_order_release);
                continue;
            }
            if (msg.hdr.code == kPulseCodePing && ctx->pulse_hist != nullptr) {
                const std::uint64_t now = ClockCycles();
                const std::uint32_t now32 = static_cast<std::uint32_t>(now & 0xFFFFFFFFULL);
                const std::uint32_t sent32 = static_cast<std::uint32_t>(msg.hdr.value.sival_int);
                const std::uint64_t d32 = static_cast<std::uint32_t>(now32 - sent32);
                ctx->pulse_hist->record(cycles_to_ns(d32, ctx->cps));
                ctx->pulses_done.fetch_add(1, std::memory_order_release);
            }
            continue;
        }
        MsgReply(rcvid, EOK, &msg.seq, sizeof(msg.seq));
    }
    return nullptr;
}

// Standard-layout attribute structure for /dev/rtprof so ocb->attr casts cleanly.
struct ResmgrState {
    iofunc_attr_t attr{};
    const char* json_buf{nullptr};
    std::size_t json_len{0};
};

int io_read_rtprof(resmgr_context_t* ctp, io_read_t* msg, RESMGR_OCB_T* raw_ocb) {
    auto* ocb = static_cast<iofunc_ocb_t*>(raw_ocb);
    int status = iofunc_read_verify(ctp, msg, ocb, nullptr);
    if (status != EOK) return status;

    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    auto* state = reinterpret_cast<ResmgrState*>(ocb->attr);
    const std::size_t total = state->json_len;
    const std::size_t off = static_cast<std::size_t>(ocb->offset);
    if (off >= total || state->json_buf == nullptr) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }

    const std::size_t req_bytes = static_cast<std::size_t>(_IO_READ_GET_NBYTES(msg));
    const std::size_t nbytes = std::min<std::size_t>(req_bytes, total - off);
    if (nbytes > 0) {
        SETIOV(ctp->iov, const_cast<char*>(state->json_buf + off), nbytes);
        _IO_SET_READ_NBYTES(ctp, static_cast<int>(nbytes));
        ocb->offset += static_cast<off_t>(nbytes);
        return _RESMGR_NPARTS(1);
    }
    _IO_SET_READ_NBYTES(ctp, 0);
    return _RESMGR_NPARTS(0);
}

class QnxBackend final : public IpcBackend {
public:
    QnxBackend() : cps_(SYSPAGE_ENTRY(qtime)->cycles_per_sec) {}

    [[nodiscard]] const char* name() const noexcept override { return "qnx-neutrino-native"; }
    [[nodiscard]] const char* os_target() const noexcept override { return "QNX Neutrino 8.0"; }
    [[nodiscard]] std::uint64_t clock_frequency_hz() const noexcept override { return cps_; }

    bool run_benchmark(const BenchConfig& cfg,
                       BenchResult& out_result,
                       std::string& out_err) override {
        unsigned flags = _NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK;
        if (!cfg.enable_priority_inheritance) {
            flags |= _NTO_CHF_FIXED_PRIORITY;
        }
        const int chid = ChannelCreate(flags);
        if (chid == -1) {
            out_err = std::string("ChannelCreate failed: ") + std::strerror(errno);
            return false;
        }

        HdrHistogram hist;
        ServerCtx sctx;
        sctx.chid = chid;
        sctx.cps = cps_;
        sctx.pulse_hist = (cfg.mode == BenchMode::PulseWakeup) ? &hist : nullptr;

        pthread_t srv_tid{};
        if (pthread_create(&srv_tid, nullptr, msg_server_thread, &sctx) != 0) {
            ChannelDestroy(chid);
            out_err = "pthread_create failed for QNX server thread";
            return false;
        }

        const int coid = ConnectAttach(ND_LOCAL_NODE, 0, chid, _NTO_SIDE_CHANNEL, 0);
        if (coid == -1) {
            sctx.stop.store(true);
            ChannelDestroy(chid);
            pthread_join(srv_tid, nullptr);
            out_err = std::string("ConnectAttach failed: ") + std::strerror(errno);
            return false;
        }

        set_thread_prio(cfg.client_priority);

        PingMsg send_msg{};
        std::uint64_t reply_seq = 0;
        const std::size_t clamped_payload = std::min<std::size_t>(cfg.payload_bytes, sizeof(send_msg.payload));
        const std::size_t msg_len = offsetof(PingMsg, payload) + clamped_payload;

        std::vector<std::uint64_t> recent;
        recent.reserve(64);

        const std::uint64_t total_iters = cfg.warmup + cfg.iterations;
        for (std::uint64_t i = 0; i < total_iters; ++i) {
            if (cfg.mode == BenchMode::PulseWakeup) {
                const std::int8_t code = (i < cfg.warmup) ? kPulseCodeWarmup : kPulseCodePing;
                const std::uint64_t expected = i + 1;
                const std::uint32_t t0 = static_cast<std::uint32_t>(ClockCycles() & 0xFFFFFFFFULL);
                if (MsgSendPulse(coid, cfg.client_priority, code, static_cast<int>(t0)) == -1) {
                    out_err = std::string("MsgSendPulse failed: ") + std::strerror(errno);
                    break;
                }
                while (sctx.pulses_done.load(std::memory_order_acquire) < expected) {
                    sched_yield();
                }
            } else {
                send_msg.seq = i;
                const std::uint64_t t0 = ClockCycles();
                if (MsgSend(coid, &send_msg, msg_len, &reply_seq, sizeof(reply_seq)) == -1) {
                    out_err = std::string("MsgSend failed: ") + std::strerror(errno);
                    break;
                }
                const std::uint64_t t1 = ClockCycles();
                if (i >= cfg.warmup) {
                    const std::uint64_t lat_ns = cycles_to_ns(t1 - t0, cps_);
                    hist.record(lat_ns);
                    if (recent.size() < 64) {
                        recent.push_back(lat_ns);
                    } else if ((i - cfg.warmup) % std::max<std::uint64_t>(1, cfg.iterations / 64) == 0) {
                        recent.erase(recent.begin());
                        recent.push_back(lat_ns);
                    }
                }
            }
        }

        MsgSendPulse(coid, cfg.client_priority, kPulseCodeStop, 0);
        sctx.stop.store(true);
        ConnectDetach(coid);
        pthread_join(srv_tid, nullptr);
        ChannelDestroy(chid);

        if (!out_err.empty()) return false;

        out_result.backend_name = name();
        out_result.os_target = os_target();
        out_result.mode = cfg.mode;
        out_result.clock_freq_hz = cps_;
        out_result.iterations = cfg.iterations;
        out_result.payload_bytes = clamped_payload;
        out_result.priority_inheritance = cfg.enable_priority_inheritance;
        out_result.stats = hist.compute_stats();
        out_result.budget_passed =
            (cfg.budget_p99_ns == 0) || (out_result.stats.p99_ns <= cfg.budget_p99_ns);
        out_result.recent_samples_ns = std::move(recent);
        out_result.histogram_ascii = hist.render_ascii_bars();
        return true;
    }

    bool serve_resmgr(const ResmgrConfig& cfg,
                      const BenchResult& initial_snapshot,
                      std::string& out_err) override {
        dispatch_t* dpp = dispatch_create();
        if (dpp == nullptr) {
            out_err = std::string("dispatch_create failed: ") + std::strerror(errno);
            return false;
        }

        resmgr_attr_t rattr{};
        rattr.nparts_max = 1;
        rattr.msg_max_size = 2048;

        resmgr_connect_funcs_t connect_funcs{};
        resmgr_io_funcs_t io_funcs{};
        iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                         _RESMGR_IO_NFUNCS, &io_funcs);
        io_funcs.read = io_read_rtprof;

        const std::string payload_str = format_result_json(initial_snapshot);
        ResmgrState state{};
        iofunc_attr_init(&state.attr, S_IFNAM | 0444, nullptr, nullptr);
        state.json_buf = payload_str.data();
        state.json_len = payload_str.size();
        state.attr.nbytes = static_cast<off_t>(state.json_len);

        const int id = resmgr_attach(dpp, &rattr, cfg.mount_path.c_str(), _FTYPE_ANY,
                                     0, &connect_funcs, &io_funcs, &state.attr);
        if (id == -1) {
            dispatch_destroy(dpp);
            out_err = std::string("resmgr_attach(") + cfg.mount_path + ") failed: " + std::strerror(errno);
            return false;
        }

        dispatch_context_t* ctp = dispatch_context_alloc(dpp);
        if (ctp == nullptr) {
            resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
            dispatch_destroy(dpp);
            out_err = "dispatch_context_alloc failed";
            return false;
        }

        std::uint64_t handled = 0;
        while (cfg.max_polls == 0 || handled < cfg.max_polls) {
            ctp = dispatch_block(ctp);
            if (ctp == nullptr) {
                if (errno == EINTR) break;
                break;
            }
            dispatch_handler(ctp);
            ++handled;
        }

        dispatch_context_free(ctp);
        resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
        dispatch_destroy(dpp);
        return true;
    }

private:
    std::uint64_t cps_{0};
};

}  // namespace

std::unique_ptr<IpcBackend> create_platform_backend() {
    return std::make_unique<QnxBackend>();
}

}  // namespace rtprof

#endif  // __QNX__
