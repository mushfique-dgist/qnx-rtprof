#include "rtprof/cli_tui.hpp"

#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <unistd.h>

namespace rtprof {

namespace {

bool parse_u64(const char* s, std::uint64_t& out) {
    if (!s || *s == '\0') return false;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s, &end, 10);
    if (end == s || *end != '\0') return false;
    out = static_cast<std::uint64_t>(v);
    return true;
}

std::string fmt_us(double ns) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << (ns / 1000.0) << " us";
    return oss.str();
}

}  // namespace

void print_usage(const char* prog) {
    std::cout
        << "rtprof — QNX 8.0 Neutrino Deterministic IPC & Resource Manager Latency Profiler\n\n"
        << "Usage:\n"
        << "  " << prog << " bench   [options]   Run IPC latency benchmark + HDR percentiles\n"
        << "  " << prog << " compare [options]   Compare roundtrip, pulse, and priority inheritance\n"
        << "  " << prog << " tui     [options]   Interactive live terminal dashboard\n"
        << "  " << prog << " resmgr  [options]   Publish live telemetry at /dev/rtprof (or sim path)\n\n"
        << "Options:\n"
        << "  --mode <msg|pulse|pi>      Benchmark mode (default: msg)\n"
        << "  --iters <N>                Measured iterations (default: 2000)\n"
        << "  --warmup <N>               Warmup iterations (default: 100)\n"
        << "  --bytes <N>                Payload bytes <= 4096 (default: 64)\n"
        << "  --no-pi                    Disable priority inheritance (for inversion testing)\n"
        << "  --budget-p99-us <US>       Fail (exit 2) if p99 latency exceeds threshold\n"
        << "  --format <text|json|csv>   Output format (default: text)\n"
        << "  --out <path>               Write report to file\n"
        << "  --mount <path>             Resource manager path (default: /dev/rtprof)\n"
        << "  --frames <N>               TUI refresh frames (default: 5)\n"
        << "  -h, --help                 Show this help\n";
}

bool parse_cli_args(int argc, char** argv, CliOptions& opts, std::string& err) {
    int i = 1;
    if (i < argc && argv[i][0] != '-') {
        opts.command = argv[i];
        ++i;
    }
    if (opts.command == "-h" || opts.command == "--help") {
        opts.show_help = true;
        return true;
    }
    if (opts.command != "bench" && opts.command != "compare" &&
        opts.command != "tui" && opts.command != "resmgr") {
        err = "Unknown command: " + opts.command;
        return false;
    }

    for (; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "-h" || a == "--help") {
            opts.show_help = true;
            return true;
        } else if (a == "--no-pi") {
            opts.bench.enable_priority_inheritance = false;
        } else if (a == "--mode" && i + 1 < argc) {
            const std::string m = argv[++i];
            if (m == "msg") opts.bench.mode = BenchMode::MsgRoundtrip;
            else if (m == "pulse") opts.bench.mode = BenchMode::PulseWakeup;
            else if (m == "pi") opts.bench.mode = BenchMode::PriorityInherit;
            else {
                err = "Invalid --mode: " + m;
                return false;
            }
        } else if (a == "--iters" && i + 1 < argc) {
            if (!parse_u64(argv[++i], opts.bench.iterations) || opts.bench.iterations == 0) {
                err = "Invalid --iters value";
                return false;
            }
        } else if (a == "--warmup" && i + 1 < argc) {
            if (!parse_u64(argv[++i], opts.bench.warmup)) {
                err = "Invalid --warmup value";
                return false;
            }
        } else if (a == "--bytes" && i + 1 < argc) {
            std::uint64_t b = 0;
            if (!parse_u64(argv[++i], b) || b > 4096) {
                err = "Invalid --bytes value (must be 0..4096)";
                return false;
            }
            opts.bench.payload_bytes = static_cast<std::size_t>(b);
        } else if (a == "--budget-p99-us" && i + 1 < argc) {
            std::uint64_t us = 0;
            if (!parse_u64(argv[++i], us)) {
                err = "Invalid --budget-p99-us value";
                return false;
            }
            opts.bench.budget_p99_ns = us * 1000ULL;
        } else if (a == "--format" && i + 1 < argc) {
            opts.format = argv[++i];
            if (opts.format != "text" && opts.format != "json" && opts.format != "csv") {
                err = "Invalid --format (use text|json|csv)";
                return false;
            }
        } else if (a == "--out" && i + 1 < argc) {
            opts.out_file = argv[++i];
        } else if (a == "--mount" && i + 1 < argc) {
            opts.resmgr.mount_path = argv[++i];
        } else if (a == "--frames" && i + 1 < argc) {
            std::uint64_t f = 0;
            if (!parse_u64(argv[++i], f) || f == 0) {
                err = "Invalid --frames value";
                return false;
            }
            opts.resmgr.max_polls = f;
        } else {
            err = "Unknown or incomplete argument: " + a;
            return false;
        }
    }
    return true;
}

void print_bench_report(const BenchResult& res) {
    std::cout << "====================================================================\n"
              << " rtprof IPC Latency Report [" << res.os_target << "]\n"
              << "====================================================================\n"
              << " Backend        : " << res.backend_name << "\n"
              << " Mode           : " << mode_to_string(res.mode) << "\n"
              << " Clock Freq     : " << res.clock_freq_hz << " Hz\n"
              << " Iterations     : " << res.iterations << " (payload " << res.payload_bytes << " B)\n"
              << " Priority Inher.: " << (res.priority_inheritance ? "ENABLED" : "DISABLED") << "\n"
              << "--------------------------------------------------------------------\n"
              << " Min / Mean     : " << fmt_us(static_cast<double>(res.stats.min_ns))
              << " / " << fmt_us(res.stats.mean_ns) << "\n"
              << " p50 / p95      : " << fmt_us(static_cast<double>(res.stats.p50_ns))
              << " / " << fmt_us(static_cast<double>(res.stats.p95_ns)) << "\n"
              << " p99 / p99.9    : " << fmt_us(static_cast<double>(res.stats.p99_ns))
              << " / " << fmt_us(static_cast<double>(res.stats.p999_ns)) << "\n"
              << " Max / StdDev   : " << fmt_us(static_cast<double>(res.stats.max_ns))
              << " / " << fmt_us(res.stats.stddev_ns) << "\n"
              << " Jitter Span    : " << fmt_us(static_cast<double>(res.stats.jitter_span_ns))
              << " (max step delta " << fmt_us(static_cast<double>(res.stats.max_delta_ns)) << ")\n"
              << " Budget Check   : " << (res.budget_passed ? "PASS" : "FAIL") << "\n"
              << " Sparkline      : " << render_sparkline(res.recent_samples_ns) << "\n"
              << "--------------------------------------------------------------------\n"
              << " HDR Latency Histogram:\n"
              << res.histogram_ascii
              << "====================================================================\n";
}

void render_tui_screen(const BenchResult& roundtrip,
                       const BenchResult& pulse,
                       const BenchResult* pi_on,
                       const BenchResult* pi_off,
                       int frame_idx) {
    if (isatty(STDOUT_FILENO)) {
        std::cout << "\033[2J\033[H";
    }
    std::cout << "+------------------------------------------------------------------+\n"
              << "| QNX 8.0 RTProf Live IPC & Determinism Dashboard   Frame #"
              << std::setw(6) << frame_idx << " |\n"
              << "| Target: " << std::left << std::setw(57) << roundtrip.os_target << "|\n"
              << "+------------------------------------------------------------------+\n"
              << "| Mode            |   p50 (us) |   p99 (us) |  p99.9 (us) | Jitter |\n"
              << "+-----------------+------------+------------+-------------+--------+\n";
    auto row = [](const char* label, const BenchResult& r) {
        std::cout << "| " << std::left << std::setw(15) << label << " | "
                  << std::right << std::setw(10) << std::fixed << std::setprecision(2)
                  << (r.stats.p50_ns / 1000.0) << " | "
                  << std::setw(10) << (r.stats.p99_ns / 1000.0) << " | "
                  << std::setw(11) << (r.stats.p999_ns / 1000.0) << " | "
                  << std::setw(6) << (r.stats.jitter_span_ns / 1000.0) << " |\n";
    };
    row("MsgSend/Reply", roundtrip);
    row("PulseWakeup", pulse);
    if (pi_on) row("PI Enabled", *pi_on);
    if (pi_off) row("PI Disabled", *pi_off);
    std::cout << "+------------------------------------------------------------------+\n"
              << " Sparkline (MsgSend): " << render_sparkline(roundtrip.recent_samples_ns) << "\n"
              << roundtrip.histogram_ascii << std::flush;
}

int run_cli(int argc, char** argv) {
    CliOptions opts;
    std::string err;
    if (!parse_cli_args(argc, argv, opts, err)) {
        std::cerr << "Error: " << err << "\n";
        print_usage(argv[0]);
        return 1;
    }
    if (opts.show_help) {
        print_usage(argv[0]);
        return 0;
    }

    auto backend = create_platform_backend();

    if (opts.command == "bench") {
        BenchResult res;
        if (!backend->run_benchmark(opts.bench, res, err)) {
            std::cerr << "Benchmark failed: " << err << "\n";
            return 1;
        }
        std::string serialized;
        if (opts.format == "json") serialized = format_result_json(res);
        else if (opts.format == "csv") serialized = format_result_csv(res);

        if (!opts.out_file.empty()) {
            std::ofstream ofs(opts.out_file);
            if (!ofs) {
                std::cerr << "Failed to write --out file: " << opts.out_file << "\n";
                return 1;
            }
            ofs << (serialized.empty() ? format_result_json(res) : serialized);
        }

        if (serialized.empty()) print_bench_report(res);
        else std::cout << serialized;

        return res.budget_passed ? 0 : 2;
    }

    if (opts.command == "compare") {
        BenchConfig c_msg = opts.bench;
        c_msg.mode = BenchMode::MsgRoundtrip;
        BenchConfig c_pulse = opts.bench;
        c_pulse.mode = BenchMode::PulseWakeup;
        BenchConfig c_pi_on = opts.bench;
        c_pi_on.mode = BenchMode::PriorityInherit;
        c_pi_on.enable_priority_inheritance = true;
        BenchConfig c_pi_off = opts.bench;
        c_pi_off.mode = BenchMode::PriorityInherit;
        c_pi_off.enable_priority_inheritance = false;

        BenchResult r_msg, r_pulse, r_pi_on, r_pi_off;
        if (!backend->run_benchmark(c_msg, r_msg, err) ||
            !backend->run_benchmark(c_pulse, r_pulse, err) ||
            !backend->run_benchmark(c_pi_on, r_pi_on, err) ||
            !backend->run_benchmark(c_pi_off, r_pi_off, err)) {
            std::cerr << "Compare failed: " << err << "\n";
            return 1;
        }
        render_tui_screen(r_msg, r_pulse, &r_pi_on, &r_pi_off, 1);
        return (r_msg.budget_passed && r_pulse.budget_passed) ? 0 : 2;
    }

    if (opts.command == "tui") {
        const std::uint64_t frames = (opts.resmgr.max_polls > 0) ? opts.resmgr.max_polls : 3;
        for (std::uint64_t f = 1; f <= frames; ++f) {
            BenchConfig c_msg = opts.bench;
            c_msg.mode = BenchMode::MsgRoundtrip;
            BenchConfig c_pulse = opts.bench;
            c_pulse.mode = BenchMode::PulseWakeup;
            BenchResult r_msg, r_pulse;
            if (!backend->run_benchmark(c_msg, r_msg, err) ||
                !backend->run_benchmark(c_pulse, r_pulse, err)) {
                std::cerr << "TUI benchmark failed: " << err << "\n";
                return 1;
            }
            render_tui_screen(r_msg, r_pulse, nullptr, nullptr, static_cast<int>(f));
            if (f < frames) usleep(150000);
        }
        return 0;
    }

    if (opts.command == "resmgr") {
        BenchResult snap;
        if (!backend->run_benchmark(opts.bench, snap, err)) {
            std::cerr << "Initial snapshot benchmark failed: " << err << "\n";
            return 1;
        }
        if (!backend->serve_resmgr(opts.resmgr, snap, err)) {
            std::cerr << "Resource manager failed: " << err << "\n";
            return 1;
        }
        std::cout << "Published rtprof telemetry (" << opts.resmgr.mount_path << ")\n";
        return 0;
    }

    return 0;
}

}  // namespace rtprof
