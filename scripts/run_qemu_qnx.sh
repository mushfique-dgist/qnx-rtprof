#!/usr/bin/env bash
set -euo pipefail

# Headless QEMU x86_64 runner for QNX 8.0 IFS images built with qnx/rtprof.build
# Automatically uses /dev/kvm when readable/writable, otherwise falls back cleanly to TCG.

IFS_IMAGE="${1:-build/qnx-rtprof-x86_64.ifs}"
MEM_MB="${QEMU_MEM_MB:-512}"
SMP_CPUS="${QEMU_SMP:-2}"

if [[ ! -f "${IFS_IMAGE}" ]]; then
    echo "ERROR: QNX IFS image not found: ${IFS_IMAGE}"
    echo "Build it after sourcing qnxsdp-env.sh:"
    echo "  make qnx-x86_64"
    echo "  mkifs -v qnx/rtprof.build build/qnx-rtprof-x86_64.ifs"
    exit 1
fi

ACCEL_ARGS=("-accel" "tcg" "-cpu" "max")
if [[ -r /dev/kvm && -w /dev/kvm ]]; then
    ACCEL_ARGS=("-enable-kvm" "-cpu" "host")
    echo "[qemu] /dev/kvm accessible -> using KVM hardware acceleration"
else
    echo "[qemu] /dev/kvm not accessible for $(id -un) -> falling back to TCG (-cpu max)"
fi

exec qemu-system-x86_64 \
    "${ACCEL_ARGS[@]}" \
    -m "${MEM_MB}" \
    -smp "${SMP_CPUS}" \
    -nographic \
    -serial mon:stdio \
    -kernel "${IFS_IMAGE}" \
    -netdev user,id=net0,hostfwd=tcp::8022-:22 \
    -device e1000,netdev=net0
