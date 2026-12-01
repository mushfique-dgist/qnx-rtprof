#ifndef __QNX__

#include "rtprof/ipc_backend.hpp"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <memory>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace rtprof {

namespace {

inline std::uint64_t monotonic_raw_ns() noexcept {
    struct timespec ts{};
#ifdef CLOCK_MONOTONIC_RAW
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

struct WireFrame {
    std::uint64_t seq{0};
    std::uint64_t send_ns{0};
    std::uint32_t payload_len{0};
    std::uint8_t payload[4096]{};
};

struct PipeServerCtx {
    int req_fd{-1};
    int rep_fd{-1};
    std::atomic<bool> stop{false};
    std::size_t frame_bytes{64};
    bool pulse_mode{false};
    HdrHistogram* pulse_hist{nullptr};
    pthread_mutex_t* pi_lock{nullptr};
};

void* sim_server_thread(void* arg) {
    auto* ctx = static_cast<PipeServerCtx*>(arg);
    WireFrame frame{};
    while (!ctx->stop.load(std::memory_order_relaxed)) {
        std::size_t got = 0;
        auto* buf = reinterpret_cast<std::uint8_t*>(&frame);
        while (got < ctx->frame_bytes) {
            const ssize_t r = ::read(ctx->req_fd, buf + got, ctx->frame_bytes - got);
            if (r == 0) return nullptr;
            if (r < 0) {
                if (errno == EINTR) continue;
                return nullptr;
            }
            got += static_cast<std::size_t>(r);
        }
        if (frame.seq == UINT64_MAX) {
            break;
        }

        if (ctx->pi_lock != nullptr) {
            pthread_mutex_lock(ctx->pi_lock);
            // Tiny deterministic critical section simulating shared resource access
            volatile std::uint64_t spin = frame.seq ^ 0x9e3779b97f4a7c15ULL;
            (void)spin;
            pthread_mutex_unlock(ctx->pi_lock);
        }

        if (ctx->pulse_mode) {
            const std::uint64_t t1 = monotonic_raw_ns();
            if (ctx->pulse_hist != nullptr && t1 >= frame.send_ns && frame.seq > 0) {
                ctx->pulse_hist->record(t1 - frame.send_ns);
            }
            std::uint64_t ack = frame.seq;
            if (::write(ctx->rep_fd, &ack, sizeof(ack)) < 0) break;
        } else {
            std::uint64_t ack = frame.seq;
            if (::write(ctx->rep_fd, &ack, sizeof(ack)) < 0) break;
        }
    }
    return nullptr;
}

class LinuxSimBackend final : public IpcBackend {
public:
    [[nodiscard]] const char* name() const noexcept override { return "linux-posix-sim"; }
    [[nodiscard]] const char* os_target() const noexcept override { return "Linux POSIX Sim (QNX-API-Parity)"; }
    [[nodiscard]] std::uint64_t clock_frequency_hz() const noexcept override { return 1000000000ULL; }

    bool run_benchmark(const BenchConfig& cfg,
                       BenchResult& out_result,
                       std::string& out_err) override {
        int req_pipe[2]{-1, -1};
        int rep_pipe[2]{-1, -1};
        if (::pipe(req_pipe) != 0 || ::pipe(rep_pipe) != 0) {
            out_err = std::string("pipe() failed: ") + std::strerror(errno);
            return false;
        }

        pthread_mutex_t pi_mutex{};
        pthread_mutexattr_t mattr{};
        pthread_mutexattr_init(&mattr);
        if (cfg.enable_priority_inheritance) {
            pthread_mutexattr_setprotocol(&mattr, PTHREAD_PRIO_INHERIT);
        } else {
            pthread_mutexattr_setprotocol(&mattr, PTHREAD_PRIO_NONE);
        }
        pthread_mutex_init(&pi_mutex, &mattr);
        pthread_mutexattr_destroy(&mattr);

        const std::size_t clamped_payload = std::min<std::size_t>(cfg.payload_bytes, 4096);
        const std::size_t frame_bytes = offsetof(WireFrame, payload) + clamped_payload;

        HdrHistogram hist;
        PipeServerCtx sctx;
        sctx.req_fd = req_pipe[0];
        sctx.rep_fd = rep_pipe[1];
        sctx.frame_bytes = frame_bytes;
        sctx.pulse_mode = (cfg.mode == BenchMode::PulseWakeup);
        sctx.pulse_hist = sctx.pulse_mode ? &hist : nullptr;
        sctx.pi_lock = (cfg.mode == BenchMode::PriorityInherit) ? &pi_mutex : nullptr;

        pthread_t srv_tid{};
        if (pthread_create(&srv_tid, nullptr, sim_server_thread, &sctx) != 0) {
            ::close(req_pipe[0]); ::close(req_pipe[1]);
            ::close(rep_pipe[0]); ::close(rep_pipe[1]);
            pthread_mutex_destroy(&pi_mutex);
            out_err = "pthread_create failed";
            return false;
        }

        WireFrame frame{};
        frame.payload_len = static_cast<std::uint32_t>(clamped_payload);
        std::vector<std::uint64_t> recent;
        recent.reserve(64);

        const std::uint64_t total_iters = cfg.warmup + cfg.iterations;
        const std::uint64_t sample_stride = std::max<std::uint64_t>(1, cfg.iterations / 64);

        for (std::uint64_t i = 0; i < total_iters; ++i) {
            frame.seq = (i < cfg.warmup) ? 0 : (i - cfg.warmup + 1);
            const std::uint64_t t0 = monotonic_raw_ns();
            frame.send_ns = t0;

            std::size_t sent = 0;
            const auto* ptr = reinterpret_cast<const std::uint8_t*>(&frame);
            while (sent < frame_bytes) {
                const ssize_t w = ::write(req_pipe[1], ptr + sent, frame_bytes - sent);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    out_err = std::string("write() failed: ") + std::strerror(errno);
                    break;
                }
                sent += static_cast<std::size_t>(w);
            }
            if (!out_err.empty()) break;

            std::uint64_t ack = 0;
            std::size_t ack_got = 0;
            auto* abuf = reinterpret_cast<std::uint8_t*>(&ack);
            while (ack_got < sizeof(ack)) {
                const ssize_t r = ::read(rep_pipe[0], abuf + ack_got, sizeof(ack) - ack_got);
                if (r <= 0) {
                    if (r < 0 && errno == EINTR) continue;
                    out_err = "read() ack failed";
                    break;
                }
                ack_got += static_cast<std::size_t>(r);
            }
            if (!out_err.empty()) break;

            const std::uint64_t t1 = monotonic_raw_ns();
            if (i >= cfg.warmup) {
                const std::uint64_t lat_ns = t1 - t0;
                if (!sctx.pulse_mode) {
                    hist.record(lat_ns);
                }
                if (recent.size() < 64) {
                    recent.push_back(lat_ns);
                } else if ((i - cfg.warmup) % sample_stride == 0) {
                    recent.erase(recent.begin());
                    recent.push_back(lat_ns);
                }
            }
        }

        frame.seq = UINT64_MAX;
        if (::write(req_pipe[1], &frame, frame_bytes) < 0) {
            // Server already exited; safe to ignore during teardown.
        }
        sctx.stop.store(true);
        pthread_join(srv_tid, nullptr);

        ::close(req_pipe[0]); ::close(req_pipe[1]);
        ::close(rep_pipe[0]); ::close(rep_pipe[1]);
        pthread_mutex_destroy(&pi_mutex);

        if (!out_err.empty()) return false;

        out_result.backend_name = name();
        out_result.os_target = os_target();
        out_result.mode = cfg.mode;
        out_result.clock_freq_hz = clock_frequency_hz();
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
        // On Linux simulation, expose telemetry via a virtual device snapshot file.
        std::string target = cfg.mount_path;
        if (target == "/dev/rtprof") {
            target = "/tmp/rtprof_dev_sim.json";
        }
        std::ofstream ofs(target, std::ios::trunc);
        if (!ofs) {
            out_err = "Failed to write Linux simulated device telemetry at " + target;
            return false;
        }
        ofs << format_result_json(initial_snapshot);
        ofs.flush();
        if (cfg.max_polls > 0) {
            return true;
        }
        return true;
    }
};

}  // namespace

std::unique_ptr<IpcBackend> create_platform_backend() {
    return std::make_unique<LinuxSimBackend>();
}

}  // namespace rtprof

#endif  // !__QNX__
