#!/usr/bin/env bash
set -euo pipefail

TARGETS=(riscv64 x86 x86_64)

for arch in "${TARGETS[@]}"; do
    echo "=== Testing ARCH=${arch} ==="
    out="$(timeout 15 make --no-print-directory ARCH="${arch}" run < /dev/null 2>&1 || true)"
    echo "${out}" | grep -E "^\[(ukernel|user|cons-srv|smp)" || true

    for pattern in \
        "\[ukernel\] krnl booting on" \
        "\[ukernel\] pmm: regions=" \
        "\[ukernel\] spawned task #0" \
        "\[ukernel\] spawned task #1" \
        "\[user #0\] Hello from preemptive U-mode" \
        "\[user #1\] Hello from preemptive U-mode" \
        "\[user #0\] Done at ticks=" \
        "\[user #1\] Done at ticks=" \
        "\[ukernel\] all user tasks exited"
    do
        if ! echo "${out}" | grep -Eq "${pattern}"; then
            echo "FAIL (${arch}): missing expected pattern: ${pattern}"
            echo "--- Full output ---"
            echo "${out}"
            exit 1
        fi
    done
    echo "PASS (${arch})"
done

echo "=== ALL TARGETS PASSED ==="
