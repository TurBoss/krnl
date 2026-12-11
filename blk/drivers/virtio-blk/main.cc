#include "drivers/rawblk_main.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    blk::run_rawblk_driver(blk::probe_virtio_blk_pci);
}
