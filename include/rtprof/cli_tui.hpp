#pragma once

#include <string>
#include <vector>

#include "rtprof/ipc_backend.hpp"

namespace rtprof {

struct CliOptions {
    std::string command{"bench"};  // bench | resmgr | tui | compare
    BenchConfig bench;
    ResmgrConfig resmgr;
    std::string format{"text"};   // text | json | csv
    std::string out_file;
    bool show_help{false};
};

bool parse_cli_args(int argc, char** argv, CliOptions& opts, std::string& err);
void print_usage(const char* prog);
void print_bench_report(const BenchResult& res);
void render_tui_screen(const BenchResult& roundtrip,
                       const BenchResult& pulse,
                       const BenchResult* pi_on,
                       const BenchResult* pi_off,
                       int frame_idx);
int run_cli(int argc, char** argv);

}  // namespace rtprof
