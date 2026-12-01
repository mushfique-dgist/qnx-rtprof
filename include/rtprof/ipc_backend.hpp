#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rtprof/hdr_histogram.hpp"

namespace rtprof {

enum class BenchMode {
    MsgRoundtrip,      // Synchronous MsgSend / MsgReceive / MsgReply
    PulseWakeup,       // Asynchronous MsgSendPulse / pulse dispatch latency
    PriorityInherit,   // Priority inversion stress with PI enabled vs disabled
};

struct BenchConfig {
    BenchMode mode{BenchMode::MsgRoundtrip};
    std::uint64_t iterations{2000};
    std::uint64_t warmup{100};
    std::size_t payload_bytes{64};
    int server_priority{20};
    int client_priority{22};
    bool enable_priority_inheritance{true};
    bool cpu_pin{false};
    std::uint64_t budget_p99_ns{0};  // 0 = no budget assertion
};

struct BenchResult {
    std::string backend_name;
    std::string os_target;
    BenchMode mode{BenchMode::MsgRoundtrip};
    std::uint64_t clock_freq_hz{0};
    std::uint64_t iterations{0};
    std::size_t payload_bytes{0};
    bool priority_inheritance{true};
    bool budget_passed{true};
    LatencyStats stats;
    std::vector<std::uint64_t> recent_samples_ns;  // Last <= 64 samples for sparkline
    std::string histogram_ascii;
};

struct ResmgrConfig {
    std::string mount_path{"/dev/rtprof"};
    std::uint64_t sample_interval_ms{100};
    std::uint64_t max_polls{0};  // 0 = run until SIGINT/SIGTERM
    bool json_output{false};
};

/**
 * Platform backend abstraction:
 * - On QNX 8.0 (__QNX__): native Neutrino IPC (ChannelCreate/MsgSend/MsgReceive/MsgReply,
 *   MsgSendPulse, ClockCycles + SYSPAGE_ENTRY(qtime)->cycles_per_sec, and /dev/rtprof resmgr).
 * - On Linux (!__QNX__): deterministic POSIX simulation backend using CLOCK_MONOTONIC_RAW,
 *   UNIX/pipe/mqueue IPC + PTHREAD_PRIO_INHERIT mutexes, and virtual device file telemetry.
 */
class IpcBackend {
public:
    virtual ~IpcBackend() = default;

    [[nodiscard]] virtual const char* name() const noexcept = 0;
    [[nodiscard]] virtual const char* os_target() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t clock_frequency_hz() const noexcept = 0;

    virtual bool run_benchmark(const BenchConfig& cfg,
                               BenchResult& out_result,
                               std::string& out_err) = 0;

    virtual bool serve_resmgr(const ResmgrConfig& cfg,
                              const BenchResult& initial_snapshot,
                              std::string& out_err) = 0;
};

std::unique_ptr<IpcBackend> create_platform_backend();

const char* mode_to_string(BenchMode mode) noexcept;
std::string format_result_json(const BenchResult& res);
std::string format_result_csv(const BenchResult& res);
std::string render_sparkline(const std::vector<std::uint64_t>& samples_ns);

}  // namespace rtprof
