#!/bin/sh
# Update the files on an already flashed VisionFive 2 SD card (BOOT FAT partition),
# preserving the GPT, SPL and U-Boot. Copies the current build, the uEnv with the
# opt-in vf2.gpu=1 bootargs, and the PowerVR Rogue firmware.
# Usage: scripts/update_vf2_sd.sh MOUNT_DIR [BUILD_DIR] [GPU_FIRMWARE_DIR]
#   e.g. scripts/update_vf2_sd.sh /run/media/$USER/BOOT build/riscv64-visionfive2 \
#            /path/to/buildroot_rootfs/target/lib/firmware
set -eu

mnt=${1:-}
if [ -z "$mnt" ]; then
    echo "usage: $0 MOUNT_DIR [BUILD_DIR] [GPU_FIRMWARE_DIR]" >&2
    exit 2
fi
[ -d "$mnt" ] || { echo "$mnt: not a directory (mount the SD BOOT partition first)" >&2; exit 1; }
d=$(cd "$(dirname "$0")" && pwd)
build=${2:-build/riscv64-visionfive2}
gpu_fw=${3:-${GPU_FIRMWARE_DIR:-$build/firmware}}
for f in krnl.bin visionfive2.dtb vf2go.bin; do
    [ -f "$build/$f" ] || { echo "missing $build/$f; build the VF2 target first" >&2; exit 1; }
done

cp -v "$build/krnl.bin" "$build/visionfive2.dtb" "$build/vf2go.bin" "$mnt/"
[ -f "$build/vf2.itb" ] && cp -v "$build/vf2.itb" "$mnt/"
cp -v "$d/vf2_uEnv.txt" "$mnt/vf2_uEnv.txt"
# PowerVR Rogue firmware, needed by gpu-srv (e.g. from a Buildroot rootfs lib/firmware)
for f in rgx.fw.36.50.54.182 rgx.sh.36.50.54.182; do
    if [ -f "$gpu_fw/$f" ]; then
        cp -v "$gpu_fw/$f" "$mnt/$f"
    elif [ -f "$build/firmware/$f" ]; then
        cp -v "$build/firmware/$f" "$mnt/$f"
    else
        echo "warning: $f not found in $gpu_fw; gpu-srv will not boot Rogue firmware" >&2
    fi
done
sync
echo "Updated $mnt. Unmount the SD card before removing it."
