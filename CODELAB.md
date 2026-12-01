# Codelab: Building a Deterministic IPC & `/dev/rtprof` Resource Manager Latency Profiler on QNX 8.0

**Target Track:** Developer Tooling & Host Tools ($4,000) + Best Codelab / Tutorial ($3,500) + Best Use of QNX-Specific Technologies ($3,500)  
**Target OS:** QNX Software Development Platform (SDP) 8.0 (QNX Everywhere) — runs on QEMU `x86_64` or Raspberry Pi 5 (`aarch64le`), with a parity POSIX simulation backend for rapid host CI.  
**Estimated Time:** 45–60 minutes

---

## Learning Objectives

By the end of this codelab, you will:
1. Understand why QNX Neutrino's synchronous message-passing IPC (`MsgSend` / `MsgReceive` / `MsgReply`) behaves differently from POSIX pipes/sockets under priority scheduling.
2. Measure sub-microsecond IPC latency without perturbation using QNX `ClockCycles()` and `SYSPAGE_ENTRY(qtime)->cycles_per_sec` paired with a zero-allocation HDR histogram (`HdrHistogram`).
3. Observe **priority inheritance** on QNX channels and verify how `_NTO_CHF_FIXED_PRIORITY` alters tail latency under contention.
4. Expose live microkernel telemetry as a POSIX pathname (`/dev/rtprof`) by implementing a QNX Resource Manager (`resmgr_attach`, `iofunc_attr_init`, `dispatch_create`).
5. Package, cross-compile with `qcc`, build an IFS boot image with `mkifs`, and verify determinism in headless QEMU.

---

## Prerequisites

- **QNX Everywhere SDP 8.0** (free non-commercial license via [myQNX](https://www.qnx.com/products/everywhere/)) installed on Linux/macOS/Windows, OR `g++` (C++20) on Linux for host simulation & CI.
- `qemu-system-x86_64` (with `/dev/kvm` optional; automatically falls back to `-accel tcg`).
- `make` and standard POSIX tools.

---

## Step 1: Architecture Overview

Real-time systems fail at the tail (`p99` / `p99.9`), not the mean. A profiler that allocates memory (`malloc`/`new`) or prints to stdout inside the measurement loop corrupts the very jitter it tries to observe.

`rtprof` separates **deterministic measurement** from **telemetry presentation**:

```text
+-----------------------+       MsgSend / MsgSendPulse       +------------------------+
|  Client Thread        | ---------------------------------> |  Server / Worker       |
|  ClockCycles() t0..t1 | <--------------------------------- |  MsgReceive / MsgReply |
+-----------------------+                                    +------------------------+
           |
           | zero-alloc record(lat_ns)
           v
+-----------------------+       read(/dev/rtprof)            +------------------------+
|  HdrHistogram (~18KB) | ---------------------------------> |  QNX Resource Manager  |
|  Fixed array buckets  |                                    |  resmgr_attach()       |
+-----------------------+                                    +------------------------+
```

Inspect the repository layout:
- `include/rtprof/hdr_histogram.hpp` & `src/hdr_histogram.cpp`: Fixed-memory log-linear histogram (100 ns linear resolution up to 25.6 us, 6-bit log sub-buckets up to >1 s) with zero heap allocations on `record()`.
- `src/backend_qnx.cpp` (`#ifdef __QNX__`): Native QNX 8.0 Neutrino implementation.
- `src/backend_linux_sim.cpp` (`#ifndef __QNX__`): POSIX parity backend (`CLOCK_MONOTONIC_RAW`, `pipe()`, `PTHREAD_PRIO_INHERIT`) so every unit test and CI budget gate runs on Linux hosts too.

---

## Step 2: Cycle-Accurate Timing Without Syscall Overhead

On Linux, `clock_gettime(CLOCK_MONOTONIC_RAW, ...)` is the standard monotonic timer. On QNX Neutrino 8.0, `ClockCycles()` reads the CPU hardware timestamp counter directly in user space, and the kernel's system page exports the exact calibration frequency:

```cpp
inline std::uint64_t cycles_to_ns(std::uint64_t cycles, std::uint64_t cps) noexcept {
    const __uint128_t num = static_cast<__uint128_t>(cycles) * 1000000000ULL;
    return static_cast<std::uint64_t>(num / cps);
}
```

Where `cps` is read once at startup from `SYSPAGE_ENTRY(qtime)->cycles_per_sec` in `src/backend_qnx.cpp`. Using `__uint128_t` avoids 64-bit overflow even at multi-GHz clock rates over long runs.

### Exercise 2.1: Run the Host Parity Build & Unit Tests
Before booting QNX in QEMU, validate the histogram math, budget checks, and CLI on your Linux host:

```bash
make linux-test
```

You should see `ALL RTPROF TESTS PASSED (5/5)` followed by `msg`, `pulse`, `compare`, and `resmgr` smoke runs.

---

## Step 3: QNX Channel Creation & Priority Inheritance

In `src/backend_qnx.cpp`, `run_benchmark()` creates a Neutrino channel with:

```cpp
unsigned flags = _NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK;
if (!cfg.enable_priority_inheritance) {
    flags |= _NTO_CHF_FIXED_PRIORITY;
}
const int chid = ChannelCreate(flags);
```

### Why This Matters
By default on QNX Neutrino, when a high-priority client sends a message via `MsgSend()` to a lower-priority server thread blocked in `MsgReceive()`, the microkernel **elevates the server thread's priority** to match the client until `MsgReply()` completes. This prevents unbounded priority inversion.

Passing `--no-pi` adds `_NTO_CHF_FIXED_PRIORITY`, disabling channel priority inheritance so you can directly measure tail latency degradation under background CPU load.

Try comparing modes side-by-side:
```bash
./build/rtprof compare --iters 2000 --warmup 100
```

---

## Step 4: Exposing Live Telemetry via `/dev/rtprof` Resource Manager

A hallmark QNX pattern is turning any service into a filesystem node so standard shell tools (`cat /dev/rtprof`) or monitoring agents can read live state without custom sockets.

In `src/backend_qnx.cpp`:
1. `dispatch_create()` allocates the QNX message dispatch handle.
2. `iofunc_func_init()` initializes default POSIX file semantics, and we override `io_funcs.read = io_read_rtprof`.
3. `resmgr_attach(dpp, &rattr, "/dev/rtprof", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &state.attr)` registers `/dev/rtprof` in the pathname space.
4. `io_read_rtprof()` uses `_IO_READ_GET_NBYTES(msg)`, `SETIOV`, `_IO_SET_READ_NBYTES()`, and `_RESMGR_NPARTS(1)` to perform zero-copy scatter/gather reply directly from the serialized JSON snapshot back to the caller's buffer.

---

## Step 5: Cross-Compile for QNX 8.0 & Boot in QEMU

Once you have sourced your QNX SDP 8.0 environment (`source ~/qnx-sdp800/qnxsdp-env.sh` or `~/qnx800/qnxsdp-env.sh`):

1. **Cross-compile `rtprof` for QNX x86_64 (or `qnx-aarch64` for Raspberry Pi 5):**
   ```bash
   make qnx-x86_64
   ```
   This invokes `q++ -Vgcc_ntox86_64 -std=c++20 -O2 -D_QNX_SOURCE` (linking LLVM `libc++` and QNX Neutrino extensions) to build `build/rtprof-qnx-x86_64` and `build/test_rtprof-qnx-x86_64`.

2. **Package & Boot in Headless QEMU (one command via `Makefile`):**
   ```bash
   make qnx-ifs
   ./scripts/run_qemu_qnx.sh build/qnx-rtprof-x86_64.ifs
   ```
   `scripts/run_qemu_qnx.sh` automatically uses `-enable-kvm -cpu host` when `/dev/kvm` is accessible, or falls back cleanly to `-accel tcg -cpu max` with `512 MB` guest RAM.

3. **Verified Live QNX 8.0 Output (`QNX localhost 8.0.0`, QEMU TCG):**
   ```text
   QNX localhost 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
   ALL RTPROF TESTS PASSED (5/5)
   MsgSend/Reply : p50 12.15 us | p95 12.65 us | p99 16.95 us | p99.9 48.97 us
   MsgSendPulse  : p50 11.65 us | p95 12.25 us | p99 15.15 us | p99.9 51.42 us
   cat /dev/rtprof -> live JSON snapshot served from QNX Resource Manager
   ```

4. **Interactive Commands Inside the QNX 8.0 Shell:**
   ```sh
   /proc/boot/test_rtprof
   /proc/boot/rtprof bench --mode msg --iters 5000 --budget-p99-us 50
   /proc/boot/rtprof resmgr --mount /dev/rtprof &
   waitfor /dev/rtprof 5
   cat /dev/rtprof
   ```

---

## Step 6: CI Latency Budget Gates

Use `--budget-p99-us` in automated hardware-in-the-loop or QEMU regression suites. `rtprof` exits with code `0` when `p99 <= budget`, or exit code `2` when a real-time deadline budget is violated:

```bash
./build/rtprof bench --mode msg --iters 5000 --budget-p99-us 40 --format json --out report.json
```

---

## Troubleshooting

- **`q++` / `mkifs` not found**: Source `qnxsdp-env.sh` from your QNX SDP 8.0 installation directory before running `make qnx-x86_64` or `make qnx-ifs`.
- **`KVM permission denied`**: Add your user to the `kvm` group or rely on `scripts/run_qemu_qnx.sh`'s automatic `-accel tcg -cpu max` fallback (note: TCG emulation has higher absolute latencies than native silicon or KVM).
- **`test_rtprof` or self-open `ENOENT` on a Resource Manager**: By default QNX Neutrino `resmgr_attach()` omits `_RESMGR_FLAG_SELF`, so a process opening its own mountpoint receives `ENOENT` to prevent single-threaded self-deadlock. Always test resource managers from a separate client process (e.g., `cat /dev/rtprof` or `fork()` as in `tests/test_rtprof.cpp`).
