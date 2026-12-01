CXX_LINUX ?= g++
QXX ?= q++
CXXFLAGS_COMMON := -std=c++20 -O2 -Wall -Wextra -Wpedantic -Iinclude
CXXFLAGS_QNX := $(CXXFLAGS_COMMON) -D_QNX_SOURCE
LDFLAGS_LINUX := -pthread
LDFLAGS_QNX :=

BUILD_DIR := build
CORE_SRCS := src/hdr_histogram.cpp src/common.cpp src/cli_tui.cpp src/backend_linux_sim.cpp src/backend_qnx.cpp
APP_SRCS := $(CORE_SRCS) src/main.cpp
TEST_SRCS := $(CORE_SRCS) tests/test_rtprof.cpp

.PHONY: all linux-build linux-test qnx-x86_64 qnx-ifs qnx-aarch64 clean

all: linux-build

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

linux-build: $(BUILD_DIR)
	$(CXX_LINUX) $(CXXFLAGS_COMMON) $(APP_SRCS) -o $(BUILD_DIR)/rtprof $(LDFLAGS_LINUX)
	$(CXX_LINUX) $(CXXFLAGS_COMMON) $(TEST_SRCS) -o $(BUILD_DIR)/test_rtprof $(LDFLAGS_LINUX)

linux-test: linux-build
	./$(BUILD_DIR)/test_rtprof
	./$(BUILD_DIR)/rtprof bench --mode msg --iters 500 --warmup 50
	./$(BUILD_DIR)/rtprof bench --mode pulse --iters 500 --warmup 50 --format json
	./$(BUILD_DIR)/rtprof compare --iters 300 --warmup 30
	./$(BUILD_DIR)/rtprof resmgr --iters 200 --mount /tmp/rtprof_smoke_dev.json && head -n 12 /tmp/rtprof_smoke_dev.json && rm -f /tmp/rtprof_smoke_dev.json

qnx-x86_64: $(BUILD_DIR)
	@command -v $(QXX) >/dev/null 2>&1 || { echo "ERROR: $(QXX) not found. Source qnxsdp-env.sh first (QNX Everywhere SDP 8.0 required)."; exit 1; }
	$(QXX) -Vgcc_ntox86_64 $(CXXFLAGS_QNX) $(APP_SRCS) -o $(BUILD_DIR)/rtprof-qnx-x86_64 $(LDFLAGS_QNX)
	$(QXX) -Vgcc_ntox86_64 $(CXXFLAGS_QNX) $(TEST_SRCS) -o $(BUILD_DIR)/test_rtprof-qnx-x86_64 $(LDFLAGS_QNX)

qnx-ifs: qnx-x86_64
	@command -v mkifs >/dev/null 2>&1 || { echo "ERROR: mkifs not found. Source qnxsdp-env.sh first."; exit 1; }
	mkifs -v qnx/rtprof.build $(BUILD_DIR)/qnx-rtprof-x86_64.ifs

qnx-aarch64: $(BUILD_DIR)
	@command -v $(QXX) >/dev/null 2>&1 || { echo "ERROR: $(QXX) not found. Source qnxsdp-env.sh first."; exit 1; }
	$(QXX) -Vgcc_ntoaarch64le $(CXXFLAGS_QNX) $(APP_SRCS) -o $(BUILD_DIR)/rtprof-qnx-aarch64 $(LDFLAGS_QNX)
	$(QXX) -Vgcc_ntoaarch64le $(CXXFLAGS_QNX) $(TEST_SRCS) -o $(BUILD_DIR)/test_rtprof-qnx-aarch64 $(LDFLAGS_QNX)

clean:
	rm -rf $(BUILD_DIR)
