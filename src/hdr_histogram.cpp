#include "rtprof/hdr_histogram.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace rtprof {

namespace {

int bit_width_u64(std::uint64_t v) noexcept {
    int bits = 0;
    while (v > 0) {
        v >>= 1;
        ++bits;
    }
    return bits;
}

}  // namespace

HdrHistogram::HdrHistogram() noexcept {
    reset();
}

void HdrHistogram::reset() noexcept {
    buckets_.fill(0);
    count_ = 0;
    min_ns_ = 0;
    max_ns_ = 0;
    prev_ns_ = 0;
    max_delta_ns_ = 0;
    overflow_count_ = 0;
    sum_ns_ = 0.0L;
    sum_sq_ns_ = 0.0L;
}

std::size_t HdrHistogram::bucket_index(std::uint64_t ns) noexcept {
    if (ns < kLinearLimitNs) {
        return static_cast<std::size_t>(ns / kLinearStepNs);
    }
    // Map [kLinearLimitNs, ...) into log2 groups of 64 sub-buckets.
    // Group 0 starts at kLinearLimitNs (25600 ns -> bit width 15).
    const int base_bits = bit_width_u64(kLinearLimitNs - 1);  // 15
    const int msb = bit_width_u64(ns);
    const int group = std::max(0, msb - base_bits - 1);
    if (static_cast<std::size_t>(group) >= kLogGroups) {
        return kTotalBuckets;  // overflow sentinel
    }
    const int shift = std::max(0, (msb - 1) - 6);
    const std::size_t sub = static_cast<std::size_t>((ns >> shift) & (kSubBucketsPerGroup - 1));
    return kLinearBuckets + static_cast<std::size_t>(group) * kSubBucketsPerGroup + sub;
}

void HdrHistogram::bucket_bounds(std::size_t idx,
                                 std::uint64_t& lower_ns,
                                 std::uint64_t& upper_ns) noexcept {
    if (idx < kLinearBuckets) {
        lower_ns = static_cast<std::uint64_t>(idx) * kLinearStepNs;
        upper_ns = lower_ns + kLinearStepNs;
        return;
    }
    const std::size_t rel = idx - kLinearBuckets;
    const std::size_t group = rel / kSubBucketsPerGroup;
    const std::size_t sub = rel % kSubBucketsPerGroup;
    const int base_bits = bit_width_u64(kLinearLimitNs - 1);  // 15
    const int msb = base_bits + 1 + static_cast<int>(group);
    const int shift = std::max(0, (msb - 1) - 6);
    const std::uint64_t group_base = std::uint64_t{1} << (msb - 1);
    const std::uint64_t step = std::uint64_t{1} << shift;
    lower_ns = group_base + static_cast<std::uint64_t>(sub) * step;
    upper_ns = lower_ns + step;
}

void HdrHistogram::record(std::uint64_t latency_ns) noexcept {
    if (count_ == 0) {
        min_ns_ = latency_ns;
        max_ns_ = latency_ns;
    } else {
        if (latency_ns < min_ns_) min_ns_ = latency_ns;
        if (latency_ns > max_ns_) max_ns_ = latency_ns;
        const std::uint64_t delta =
            (latency_ns >= prev_ns_) ? (latency_ns - prev_ns_) : (prev_ns_ - latency_ns);
        if (delta > max_delta_ns_) max_delta_ns_ = delta;
    }
    prev_ns_ = latency_ns;
    ++count_;
    sum_ns_ += static_cast<long double>(latency_ns);
    sum_sq_ns_ += static_cast<long double>(latency_ns) * static_cast<long double>(latency_ns);

    const std::size_t idx = bucket_index(latency_ns);
    if (idx >= kTotalBuckets) {
        ++overflow_count_;
        ++buckets_[kTotalBuckets - 1];
    } else {
        ++buckets_[idx];
    }
}

std::uint64_t HdrHistogram::percentile_ns(double pct) const noexcept {
    if (count_ == 0) return 0;
    if (pct <= 0.0) return min_ns_;
    if (pct >= 100.0) return max_ns_;

    const double clamped = std::clamp(pct, 0.0, 100.0);
    const auto target = static_cast<std::uint64_t>(
        std::ceil((clamped / 100.0) * static_cast<double>(count_)));
    std::uint64_t cumulative = 0;
    for (std::size_t i = 0; i < kTotalBuckets; ++i) {
        cumulative += buckets_[i];
        if (cumulative >= target) {
            std::uint64_t lo = 0, hi = 0;
            bucket_bounds(i, lo, hi);
            const std::uint64_t mid = lo + (hi - lo) / 2;
            return std::clamp(mid, min_ns_, max_ns_);
        }
    }
    return max_ns_;
}

LatencyStats HdrHistogram::compute_stats() const noexcept {
    LatencyStats s{};
    s.count = count_;
    s.overflow_count = overflow_count_;
    if (count_ == 0) return s;

    s.min_ns = min_ns_;
    s.max_ns = max_ns_;
    s.jitter_span_ns = max_ns_ - min_ns_;
    s.max_delta_ns = max_delta_ns_;

    const long double n = static_cast<long double>(count_);
    const long double mean = sum_ns_ / n;
    const long double ex2 = sum_sq_ns_ / n;
    const long double var = std::max(0.0L, ex2 - mean * mean);
    s.mean_ns = static_cast<double>(mean);
    s.stddev_ns = static_cast<double>(std::sqrt(var));

    s.p50_ns = percentile_ns(50.0);
    s.p95_ns = percentile_ns(95.0);
    s.p99_ns = percentile_ns(99.0);
    s.p999_ns = percentile_ns(99.9);
    return s;
}

std::vector<BucketView> HdrHistogram::non_empty_buckets() const {
    std::vector<BucketView> out;
    for (std::size_t i = 0; i < kTotalBuckets; ++i) {
        if (buckets_[i] > 0) {
            std::uint64_t lo = 0, hi = 0;
            bucket_bounds(i, lo, hi);
            out.push_back(BucketView{lo, hi, buckets_[i]});
        }
    }
    return out;
}

std::string HdrHistogram::render_ascii_bars(std::size_t width) const {
    auto views = non_empty_buckets();
    if (views.empty()) return "(no samples)\n";

    std::uint64_t max_cnt = 1;
    for (const auto& v : views) {
        if (v.count > max_cnt) max_cnt = v.count;
    }

    // Group dense linear buckets if > 14 rows so terminal view stays crisp.
    const std::size_t max_rows = 14;
    std::vector<BucketView> compact;
    if (views.size() <= max_rows) {
        compact = std::move(views);
    } else {
        const std::size_t stride = (views.size() + max_rows - 1) / max_rows;
        for (std::size_t i = 0; i < views.size(); i += stride) {
            BucketView merged = views[i];
            for (std::size_t j = 1; j < stride && (i + j) < views.size(); ++j) {
                merged.upper_ns = views[i + j].upper_ns;
                merged.count += views[i + j].count;
            }
            compact.push_back(merged);
        }
        max_cnt = 1;
        for (const auto& v : compact) {
            if (v.count > max_cnt) max_cnt = v.count;
        }
    }

    std::ostringstream oss;
    for (const auto& v : compact) {
        const double lo_us = static_cast<double>(v.lower_ns) / 1000.0;
        const double hi_us = static_cast<double>(v.upper_ns) / 1000.0;
        const std::size_t len = static_cast<std::size_t>(
            std::max<double>(1.0, (static_cast<double>(v.count) / max_cnt) * width));
        oss << "  [" << std::fixed << std::setprecision(1) << std::setw(7) << lo_us
            << " .. " << std::setw(7) << hi_us << " us) | ";
        for (std::size_t b = 0; b < len; ++b) oss << '#';
        oss << " (" << v.count << ")\n";
    }
    return oss.str();
}

}  // namespace rtprof
