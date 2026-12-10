ARCH ?= riscv64

CXX     := clang++
AS      := clang
AR      := llvm-ar
LD      := ld.lld
LLDLINK := lld-link

ifeq ($(ARCH),riscv64)
  PLATFORM    ?= qemu-virt
  TRIPLE      := riscv64-unknown-none-elf
  USER_TRIPLE := riscv64-unknown-none-elf
  ARCHFLAGS   := -march=rv64imac -mabi=lp64 -mcmodel=medany
  USER_AFLAGS := -march=rv64imac -mabi=lp64 -mcmodel=medany
  USER_LD     := user/user64.ld
  QEMU        := qemu-system-riscv64
  QEMUFLAGS   := -machine virt -smp 2 -nographic -bios default -m 128M \
                 -global virtio-mmio.force-legacy=false \
                 -drive file=build/disk.img,format=raw,if=none,id=hd0 \
                 -device virtio-blk-device,drive=hd0 \
                 -netdev user,id=net0 \
                 -device virtio-net-device,netdev=net0,mac=52:54:00:12:34:56
else ifeq ($(ARCH),aarch64)
  PLATFORM    ?= qemu-virt
  TRIPLE      := aarch64-unknown-none-elf
  USER_TRIPLE := aarch64-unknown-none-elf
  ARCHFLAGS   := -mcpu=cortex-a57 -mgeneral-regs-only
  USER_AFLAGS := -mcpu=cortex-a57 -mgeneral-regs-only
  USER_LD     := user/user64.ld
  QEMU        := qemu-system-aarch64
  QEMUFLAGS   := -machine virt -cpu cortex-a57 -smp 2 -nographic -m 128M \
                 -global virtio-mmio.force-legacy=false \
                 -drive file=build/disk.img,format=raw,if=none,id=hd0 \
                 -device virtio-blk-device,drive=hd0 \
                 -netdev user,id=net0 \
                 -device virtio-net-device,netdev=net0,mac=52:54:00:12:34:56
else ifeq ($(ARCH),x86)
  PLATFORM    ?= pc-bios
  TRIPLE      := i686-unknown-none-elf
  USER_TRIPLE := i686-unknown-none-elf
  ARCHFLAGS   := -march=i686 -mno-mmx -mno-sse -mno-sse2 -msoft-float
  USER_AFLAGS := -march=i686 -mno-mmx -mno-sse -mno-sse2 -msoft-float
  USER_LD     := user/user32.ld
  QEMU        := qemu-system-i386
  QEMUFLAGS   := -machine pc -nographic -no-reboot -m 128M \
                 -drive file=build/disk.img,format=raw,if=none,id=hd0 \
                 -device virtio-blk-pci,drive=hd0,disable-modern=on \
                 -netdev user,id=net0 \
                 -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56,disable-modern=on
else ifeq ($(ARCH),ppc32)
  PLATFORM    ?= mac99
  TRIPLE      := powerpc-unknown-none-elf
  USER_TRIPLE := powerpc-unknown-none-elf
  ARCHFLAGS   := -mcpu=7400 -msoft-float -mbig-endian
  USER_AFLAGS := -mcpu=7400 -msoft-float -mbig-endian
  USER_LD     := user/user32.ld
  QEMU        := qemu-system-ppc
  QEMUFLAGS   := -machine mac99 -nographic -m 128M
else ifeq ($(ARCH),x86_64)
  PLATFORM    ?= efi
  TRIPLE      := x86_64-unknown-windows
  USER_TRIPLE := x86_64-unknown-none-elf
  ARCHFLAGS   := -mno-red-zone -mno-stack-arg-probe -mno-mmx -mno-sse -mno-sse2 -msoft-float
  USER_AFLAGS := -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -msoft-float -mcmodel=large
  USER_LD     := user/user64.ld
  OVMF        ?= /usr/share/qemu/edk2-x86_64-code.fd
  QEMU        := qemu-system-x86_64
  QEMUFLAGS   := -machine pc -nographic -no-reboot -m 128M -drive if=pflash,format=raw,readonly=on,file=$(OVMF) \
                 -drive file=build/disk.img,format=raw,if=none,id=hd0 \
                 -device virtio-blk-pci,drive=hd0,disable-modern=on \
                 -netdev user,id=net0 \
                 -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56,disable-modern=on
else
  $(error Unsupported ARCH=$(ARCH). Supported: riscv64, aarch64, x86, x86_64)
endif

UKERNEL_DIR := build/$(ARCH)/ukernel
UKERNEL_LIB := build/$(ARCH)/libukernel.a
USER_DIR    := build/$(ARCH)/user
BUILD_DIR   := build/$(ARCH)-$(PLATFORM)
HAL_DIR     := hal/$(ARCH)/$(PLATFORM)

COMMON_FLAGS := \
	--target=$(TRIPLE) \
	$(ARCHFLAGS) \
	-ffreestanding \
	-Iinclude \
	-Wall -Wextra -Werror

ifneq ($(ARCH),x86_64)
  COMMON_FLAGS += -fno-pic -fno-pie
endif

CXXFLAGS := \
	$(COMMON_FLAGS) \
	-std=c++20 \
	-O2 \
	-fno-exceptions \
	-fno-rtti \
	-fno-threadsafe-statics \
	-fno-use-cxa-atexit \
	-nostdinc++ \
	-ffunction-sections \
	-fdata-sections

ASFLAGS := $(COMMON_FLAGS)

USER_CXXFLAGS := \
	--target=$(USER_TRIPLE) \
	$(USER_AFLAGS) \
	-ffreestanding \
	-fno-pic \
	-fno-pie \
	-Iinclude \
	-Wall -Wextra -Werror \
	-std=c++20 \
	-O2 \
	-fno-exceptions \
	-fno-rtti \
	-fno-threadsafe-statics \
	-fno-use-cxa-atexit \
	-nostdinc++ \
	-ffunction-sections \
	-fdata-sections

UKERNEL_OBJS := \
	$(UKERNEL_DIR)/mem.o \
	$(UKERNEL_DIR)/pmm.o \
	$(UKERNEL_DIR)/elf.o \
	$(UKERNEL_DIR)/main.o

USER_ELFS := \
	$(USER_DIR)/cons-srv.elf \
	$(USER_DIR)/blk-srv.elf \
	$(USER_DIR)/fs-srv.elf \
	$(USER_DIR)/net-srv.elf \
	$(USER_DIR)/tmpfs-srv.elf \
	$(USER_DIR)/hello.elf \
	$(USER_DIR)/sh.elf

.PHONY: all run test clean

ifeq ($(ARCH),x86_64)

ESP_DIR  := $(BUILD_DIR)/esp
TARGET   := $(ESP_DIR)/EFI/BOOT/BOOTX64.EFI

HAL_OBJS := \
	$(BUILD_DIR)/hal/trap.o \
	$(BUILD_DIR)/hal/boot_mods.o \
	$(BUILD_DIR)/hal/hal.o

all: $(TARGET)

$(TARGET): $(HAL_OBJS) $(UKERNEL_LIB)
	@mkdir -p $(dir $@)
	$(LLDLINK) /subsystem:efi_application /entry:efi_main /nodefaultlib /opt:ref /out:$@ $(HAL_OBJS) $(UKERNEL_LIB)

run: $(TARGET) build/disk.img
	$(QEMU) $(QEMUFLAGS) -drive format=raw,file=fat:rw:$(ESP_DIR)

else

TARGET := $(BUILD_DIR)/krnl.elf

LDFLAGS := \
	-T $(HAL_DIR)/linker.ld \
	--gc-sections \
	-nostdlib

HAL_OBJS := \
	$(BUILD_DIR)/hal/start.o \
	$(BUILD_DIR)/hal/trap.o \
	$(BUILD_DIR)/hal/boot_mods.o \
	$(BUILD_DIR)/hal/hal.o

all: $(TARGET)

$(TARGET): $(HAL_OBJS) $(UKERNEL_LIB) $(HAL_DIR)/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(HAL_OBJS) $(UKERNEL_LIB)

$(BUILD_DIR)/hal/start.o: $(HAL_DIR)/start.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

run: $(TARGET) build/disk.img
	$(QEMU) $(QEMUFLAGS) -kernel $(TARGET)

endif

build/disk.img: Makefile
	@rm -rf build/rootfs
	@mkdir -p build/rootfs/etc
	@printf 'Welcome to krnl Plan 9 USTAR FS!\n' > build/rootfs/etc/motd
	@printf 'krnl 0.16 (Plan 9 multi-server microkernel)\n' > build/rootfs/etc/version
	@tar --format=ustar -C build/rootfs -cf $@ etc/motd etc/version
	@truncate -s 65536 $@

# Standalone per-ISA user-space ELF binaries.
$(USER_DIR)/cons-srv.elf: user/cons-srv/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/cons-srv/main.cpp -o $(USER_DIR)/cons-srv.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/cons-srv.o

$(USER_DIR)/blk-srv.elf: user/blk-srv/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/blk-srv/main.cpp -o $(USER_DIR)/blk-srv.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/blk-srv.o

$(USER_DIR)/fs-srv.elf: user/fs-srv/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/fs-srv/main.cpp -o $(USER_DIR)/fs-srv.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/fs-srv.o

$(USER_DIR)/net-srv.elf: user/net-srv/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/net-srv/main.cpp -o $(USER_DIR)/net-srv.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/net-srv.o

$(USER_DIR)/hello.elf: user/hello/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/hello/main.cpp -o $(USER_DIR)/hello.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/hello.o

$(USER_DIR)/sh.elf: user/sh/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/sh/main.cpp -o $(USER_DIR)/sh.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/sh.o

$(USER_DIR)/tmpfs-srv.elf: user/tmpfs-srv/main.cpp user/common/ring_client.hpp include/abi/ring.hpp include/abi/syscall.hpp $(USER_LD)
	@mkdir -p $(dir $@)
	$(CXX) $(USER_CXXFLAGS) -c user/tmpfs-srv/main.cpp -o $(USER_DIR)/tmpfs-srv.o
	$(LD) -T $(USER_LD) --gc-sections -nostdlib -o $@ $(USER_DIR)/tmpfs-srv.o

$(BUILD_DIR)/hal/boot_mods.o: hal/common/boot_mods.S $(USER_ELFS)
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -I$(USER_DIR) -c $< -o $@

$(BUILD_DIR)/hal/trap.o: $(HAL_DIR)/trap.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/hal.o: $(HAL_DIR)/hal.cpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# Platform-independent microkernel archive (built once per ISA).
$(UKERNEL_DIR)/mem.o: ukernel/mem.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_DIR)/pmm.o: ukernel/pmm.cpp ukernel/pmm.hpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_DIR)/elf.o: ukernel/elf.cpp ukernel/elf.hpp ukernel/pmm.hpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_DIR)/main.o: ukernel/main.cpp ukernel/pmm.hpp ukernel/elf.hpp include/hal/hal.hpp include/abi/ring.hpp include/abi/syscall.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_LIB): $(UKERNEL_OBJS)
	$(AR) rcs $@ $(UKERNEL_OBJS)

test:
	@bash scripts/test.sh

clean:
	rm -rf build
