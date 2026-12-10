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
        "\[ukernel\] mapped dyn user page" \
        "\[user\] Hello, world from U-mode!" \
        "\[user\] Observed timer ticks =" \
        "\[ukernel\] user process exited \(code=0"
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
