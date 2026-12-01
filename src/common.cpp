#include "rtprof/ipc_backend.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace rtprof {

const char* mode_to_string(BenchMode mode) noexcept {
    switch (mode) {
        case BenchMode::MsgRoundtrip: return "msg_roundtrip";
        case BenchMode::PulseWakeup: return "pulse_wakeup";
        case BenchMode::PriorityInherit: return "priority_inherit";
    }
    return "unknown";
}

std::string render_sparkline(const std::vector<std::uint64_t>& samples_ns) {
    if (samples_ns.empty()) return "";
    static constexpr const char* kBars[] = {".", ":", "-", "=", "+", "*", "#", "%"};
    const auto [min_it, max_it] = std::minmax_element(samples_ns.begin(), samples_ns.end());
    const std::uint64_t lo = *min_it;
    const std::uint64_t span = (*max_it > lo) ? (*max_it - lo) : 1;

    std::string out;
    out.reserve(samples_ns.size());
    for (std::uint64_t v : samples_ns) {
        std::size_t idx = static_cast<std::size_t>(((v - lo) * 7) / span);
        if (idx > 7) idx = 7;
        out += kBars[idx];
    }
    return out;
}

std::string format_result_json(const BenchResult& res) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "{\n"
        << "  \"backend\": \"" << res.backend_name << "\",\n"
        << "  \"os_target\": \"" << res.os_target << "\",\n"
        << "  \"mode\": \"" << mode_to_string(res.mode) << "\",\n"
        << "  \"clock_freq_hz\": " << res.clock_freq_hz << ",\n"
        << "  \"iterations\": " << res.iterations << ",\n"
        << "  \"payload_bytes\": " << res.payload_bytes << ",\n"
        << "  \"priority_inheritance\": " << (res.priority_inheritance ? "true" : "false") << ",\n"
        << "  \"budget_passed\": " << (res.budget_passed ? "true" : "false") << ",\n"
        << "  \"stats\": {\n"
        << "    \"count\": " << res.stats.count << ",\n"
        << "    \"min_ns\": " << res.stats.min_ns << ",\n"
        << "    \"max_ns\": " << res.stats.max_ns << ",\n"
        << "    \"mean_ns\": " << res.stats.mean_ns << ",\n"
        << "    \"stddev_ns\": " << res.stats.stddev_ns << ",\n"
        << "    \"p50_ns\": " << res.stats.p50_ns << ",\n"
        << "    \"p95_ns\": " << res.stats.p95_ns << ",\n"
        << "    \"p99_ns\": " << res.stats.p99_ns << ",\n"
        << "    \"p999_ns\": " << res.stats.p999_ns << ",\n"
        << "    \"jitter_span_ns\": " << res.stats.jitter_span_ns << ",\n"
        << "    \"max_delta_ns\": " << res.stats.max_delta_ns << ",\n"
        << "    \"overflow_count\": " << res.stats.overflow_count << "\n"
        << "  }\n"
        << "}\n";
    return oss.str();
}

std::string format_result_csv(const BenchResult& res) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "backend,os_target,mode,iterations,payload_bytes,pi_enabled,budget_passed,"
           "min_ns,p50_ns,p95_ns,p99_ns,p999_ns,max_ns,mean_ns,stddev_ns,jitter_span_ns,max_delta_ns\n";
    oss << res.backend_name << ","
        << res.os_target << ","
        << mode_to_string(res.mode) << ","
        << res.iterations << ","
        << res.payload_bytes << ","
        << (res.priority_inheritance ? 1 : 0) << ","
        << (res.budget_passed ? 1 : 0) << ","
        << res.stats.min_ns << ","
        << res.stats.p50_ns << ","
        << res.stats.p95_ns << ","
        << res.stats.p99_ns << ","
        << res.stats.p999_ns << ","
        << res.stats.max_ns << ","
        << res.stats.mean_ns << ","
        << res.stats.stddev_ns << ","
        << res.stats.jitter_span_ns << ","
        << res.stats.max_delta_ns << "\n";
    return oss.str();
}

}  // namespace rtprof
