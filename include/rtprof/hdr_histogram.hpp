#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rtprof {

struct LatencyStats {
    std::uint64_t count{0};
    std::uint64_t min_ns{0};
    std::uint64_t max_ns{0};
    double mean_ns{0.0};
    double stddev_ns{0.0};
    std::uint64_t p50_ns{0};
    std::uint64_t p95_ns{0};
    std::uint64_t p99_ns{0};
    std::uint64_t p999_ns{0};
    std::uint64_t jitter_span_ns{0};   // max_ns - min_ns
    std::uint64_t max_delta_ns{0};     // max |lat[i] - lat[i-1]|
    std::uint64_t overflow_count{0};
};

struct BucketView {
    std::uint64_t lower_ns{0};
    std::uint64_t upper_ns{0};
    std::uint64_t count{0};
};

/**
 * Fixed-memory log-linear latency histogram with zero heap allocations on record().
 * Covers [0, 100 ms) with 100 ns resolution in the sub-10 us hot band and
 * logarithmic precision above 10 us, keeping memory strictly bounded (~18 KB).
 */
class HdrHistogram {
public:
    static constexpr std::size_t kLinearBuckets = 256;       // 0..25.6 us @ 100 ns
    static constexpr std::size_t kLogGroups = 16;            // 25.6 us .. ~1.6 s
    static constexpr std::size_t kSubBucketsPerGroup = 64;   // 6-bit mantissa precision
    static constexpr std::size_t kTotalBuckets =
        kLinearBuckets + (kLogGroups * kSubBucketsPerGroup);
    static constexpr std::uint64_t kLinearStepNs = 100;
    static constexpr std::uint64_t kLinearLimitNs = kLinearBuckets * kLinearStepNs;

    HdrHistogram() noexcept;

    void reset() noexcept;
    void record(std::uint64_t latency_ns) noexcept;

    [[nodiscard]] LatencyStats compute_stats() const noexcept;
    [[nodiscard]] std::uint64_t percentile_ns(double pct) const noexcept;
    [[nodiscard]] std::vector<BucketView> non_empty_buckets() const;
    [[nodiscard]] std::string render_ascii_bars(std::size_t width = 36) const;

private:
    static std::size_t bucket_index(std::uint64_t ns) noexcept;
    static void bucket_bounds(std::size_t idx,
                              std::uint64_t& lower_ns,
                              std::uint64_t& upper_ns) noexcept;

    std::array<std::uint64_t, kTotalBuckets> buckets_{};
    std::uint64_t count_{0};
    std::uint64_t min_ns_{0};
    std::uint64_t max_ns_{0};
    std::uint64_t prev_ns_{0};
    std::uint64_t max_delta_ns_{0};
    std::uint64_t overflow_count_{0};
    long double sum_ns_{0.0L};
    long double sum_sq_ns_{0.0L};
};

}  // namespace rtprof
