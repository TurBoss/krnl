#!/usr/bin/env bash
set -euo pipefail

TARGETS=(riscv64 aarch64 x86 x86_64)

for arch in "${TARGETS[@]}"; do
    echo "=== Testing ARCH=${arch} ==="
    out="$(timeout 15 make --no-print-directory ARCH="${arch}" run < /dev/null 2>&1 || true)"
    echo "${out}" | grep -E "^\[(ukernel|user|cons-srv|smp)" || true

    for pattern in \
        "\[ukernel\] krnl booting on" \
        "\[ukernel\] pmm: regions=" \
        "\[ukernel\] spawned task #0 \(cons-srv\) aspace=1" \
        "\[ukernel\] spawned task #1 \(blk-srv\) aspace=2" \
        "\[ukernel\] spawned task #2 \(fs-srv\) aspace=3" \
        "\[ukernel\] spawned task #3 \(hello\) aspace=4" \
        "\[ukernel\] spawned task #4 \(hello\) aspace=5" \
        "\[cons-srv\] driving UART directly from U-mode \(zero-copy SHM ready\)" \
        "\[user #3\] Hello via zero-copy SHM! \(dev_map=EPERM, spawned=#4\)" \
        "\[user #4\] Hello via zero-copy SHM! \(dev_map=EPERM\)" \
        "\[user #3\] Done ticks=" \
        "\[user #4\] Done ticks=" \
        "\[ukernel\] all client tasks exited"
    do
        if ! echo "${out}" | grep -Eq "${pattern}"; then
            echo "FAIL (${arch}): missing expected pattern: ${pattern}"
            echo "--- Full output ---"
            echo "${out}"
            exit 1
        fi
    done

    if [[ "${arch}" == "riscv64" || "${arch}" == "aarch64" ]]; then
        if ! echo "${out}" | grep -Eq "\[smp\] core 0 <-> core 1 inter-core IPI ping/pong OK \(reply=0x1235\)"; then
            echo "FAIL (${arch}): missing SMP inter-core ping/pong"
            echo "--- Full output ---"
            echo "${out}"
            exit 1
        fi
        if ! echo "${out}" | grep -Eq 'motd="Welcome to krnl Plan 9 USTAR FS!" remote_core1=[12]'; then
            echo "FAIL (${arch}): missing USTAR fs-srv /etc/motd or /dev/remote"
            echo "--- Full output ---"
            echo "${out}"
            exit 1
        fi
    fi
    echo "PASS (${arch})"
done

echo "=== ALL TARGETS PASSED ==="
