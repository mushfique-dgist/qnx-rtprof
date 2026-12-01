#include "rtprof/cli_tui.hpp"
#include "rtprof/hdr_histogram.hpp"
#include "rtprof/ipc_backend.hpp"

#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

void test_hdr_histogram_linear_and_log() {
    rtprof::HdrHistogram hist;
    for (int i = 1; i <= 100; ++i) {
        hist.record(static_cast<std::uint64_t>(i) * 100ULL);  // 100 ns .. 10,000 ns
    }
    const auto stats = hist.compute_stats();
    assert(stats.count == 100);
    assert(stats.min_ns == 100);
    assert(stats.max_ns == 10000);
    assert(stats.jitter_span_ns == 9900);
    assert(stats.p50_ns >= 4900 && stats.p50_ns <= 5200);
    assert(stats.p95_ns >= 9400 && stats.p95_ns <= 9700);
    assert(stats.p99_ns >= 9800 && stats.p99_ns <= 10000);

    // Log band (> 25.6 us)
    hist.record(50000ULL);
    hist.record(250000ULL);
    hist.record(2000000ULL);
    const auto stats2 = hist.compute_stats();
    assert(stats2.count == 103);
    assert(stats2.max_ns == 2000000ULL);
    assert(stats2.overflow_count == 0);

    const std::string bars = hist.render_ascii_bars(24);
    assert(bars.find("#") != std::string::npos);
    std::cout << "[PASS] test_hdr_histogram_linear_and_log\n";
}

void test_hdr_histogram_empty_and_reset() {
    rtprof::HdrHistogram hist;
    const auto empty_stats = hist.compute_stats();
    assert(empty_stats.count == 0);
    assert(empty_stats.p99_ns == 0);
    hist.record(4200);
    assert(hist.compute_stats().count == 1);
    hist.reset();
    assert(hist.compute_stats().count == 0);
    std::cout << "[PASS] test_hdr_histogram_empty_and_reset\n";
}

void test_ipc_roundtrip_and_pulse_and_pi() {
    auto backend = rtprof::create_platform_backend();
    assert(backend != nullptr);
    assert(backend->clock_frequency_hz() > 0);

    rtprof::BenchConfig cfg;
    cfg.mode = rtprof::BenchMode::MsgRoundtrip;
    cfg.iterations = 300;
    cfg.warmup = 30;
    cfg.payload_bytes = 128;
    cfg.budget_p99_ns = 50000000ULL;  // generous 50 ms budget for shared CI/VM

    rtprof::BenchResult res;
    std::string err;
    assert(backend->run_benchmark(cfg, res, err));
    assert(err.empty());
    assert(res.stats.count == 300);
    assert(res.stats.min_ns <= res.stats.p50_ns);
    assert(res.stats.p50_ns <= res.stats.p99_ns);
    assert(res.stats.p99_ns <= res.stats.max_ns);
    assert(res.budget_passed);
    assert(!res.recent_samples_ns.empty());

    // Pulse wakeup mode
    cfg.mode = rtprof::BenchMode::PulseWakeup;
    rtprof::BenchResult pulse_res;
    assert(backend->run_benchmark(cfg, pulse_res, err));
    assert(pulse_res.stats.count == 300);

    // Priority inheritance mode
    cfg.mode = rtprof::BenchMode::PriorityInherit;
    cfg.enable_priority_inheritance = true;
    rtprof::BenchResult pi_res;
    assert(backend->run_benchmark(cfg, pi_res, err));
    assert(pi_res.stats.count == 300);
    assert(pi_res.priority_inheritance);

    std::cout << "[PASS] test_ipc_roundtrip_and_pulse_and_pi\n";
}

void test_json_csv_and_resmgr_snapshot() {
    auto backend = rtprof::create_platform_backend();
    rtprof::BenchConfig cfg;
    cfg.iterations = 100;
    cfg.warmup = 10;
    rtprof::BenchResult res;
    std::string err;
    assert(backend->run_benchmark(cfg, res, err));

    const std::string json = rtprof::format_result_json(res);
    assert(json.find("\"backend\"") != std::string::npos);
    assert(json.find("\"p99_ns\"") != std::string::npos);

    const std::string csv = rtprof::format_result_csv(res);
    assert(csv.find("backend,os_target,mode") != std::string::npos);

    const std::string spark = rtprof::render_sparkline(res.recent_samples_ns);
    assert(!spark.empty());

    rtprof::ResmgrConfig rcfg;
#ifdef __QNX__
    rcfg.mount_path = "/dev/rtprof_test";
    rcfg.max_polls = 3;  // open + single read + close
    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        int fd = -1;
        for (int tries = 0; tries < 200 && fd < 0; ++tries) {
            fd = ::open(rcfg.mount_path.c_str(), O_RDONLY);
            if (fd < 0) usleep(10000);
        }
        if (fd < 0) {
            std::perror("test_rtprof child open(/dev/rtprof_test)");
            _exit(2);
        }
        char buf[4096]{};
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n <= 0) _exit(3);
        const std::string body(buf, static_cast<std::size_t>(n));
        if (body.find("\"qnx-neutrino-native\"") == std::string::npos ||
            body.find("\"p99_ns\"") == std::string::npos) {
            _exit(4);
        }
        _exit(0);
    }
    assert(backend->serve_resmgr(rcfg, res, err));
    int wstatus = 0;
    assert(::waitpid(pid, &wstatus, 0) == pid);
    assert(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
#else
    rcfg.mount_path = "/tmp/rtprof_unit_test_dev.json";
    rcfg.max_polls = 1;
    assert(backend->serve_resmgr(rcfg, res, err));
    assert(std::filesystem::exists(rcfg.mount_path));
    std::filesystem::remove(rcfg.mount_path);
#endif
    std::cout << "[PASS] test_json_csv_and_resmgr_snapshot\n";
}

void test_cli_arg_parsing() {
    rtprof::CliOptions opts;
    std::string err;
    char arg0[] = "rtprof";
    char arg1[] = "bench";
    char arg2[] = "--mode";
    char arg3[] = "pulse";
    char arg4[] = "--iters";
    char arg5[] = "250";
    char arg6[] = "--budget-p99-us";
    char arg7[] = "100";
    char arg8[] = "--format";
    char arg9[] = "json";
    char* argv[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6, arg7, arg8, arg9};
    assert(rtprof::parse_cli_args(10, argv, opts, err));
    assert(opts.command == "bench");
    assert(opts.bench.mode == rtprof::BenchMode::PulseWakeup);
    assert(opts.bench.iterations == 250);
    assert(opts.bench.budget_p99_ns == 100000ULL);
    assert(opts.format == "json");

    char bad[] = "--bogus";
    char* bad_argv[] = {arg0, arg1, bad};
    assert(!rtprof::parse_cli_args(3, bad_argv, opts, err));
    std::cout << "[PASS] test_cli_arg_parsing\n";
}

}  // namespace

int main() {
    test_hdr_histogram_linear_and_log();
    test_hdr_histogram_empty_and_reset();
    test_ipc_roundtrip_and_pulse_and_pi();
    test_json_csv_and_resmgr_snapshot();
    test_cli_arg_parsing();
    std::cout << "ALL RTPROF TESTS PASSED (5/5)\n";
    return 0;
}
