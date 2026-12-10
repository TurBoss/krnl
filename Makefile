ARCH ?= riscv64

CXX     := clang++
AS      := clang
AR      := llvm-ar
LD      := ld.lld
LLDLINK := lld-link
OBJCOPY := llvm-objcopy

ifeq ($(ARCH),riscv64)
  PLATFORM  ?= qemu-virt
  TRIPLE    := riscv64-unknown-none-elf
  ARCHFLAGS := -march=rv64imac -mabi=lp64 -mcmodel=medany
  QEMU      := qemu-system-riscv64
  QEMUFLAGS := -machine virt -smp 2 -nographic -bios default -m 128M
else ifeq ($(ARCH),aarch64)
  PLATFORM  ?= qemu-virt
  TRIPLE    := aarch64-unknown-none-elf
  ARCHFLAGS := -mcpu=cortex-a57 -mgeneral-regs-only
  QEMU      := qemu-system-aarch64
  QEMUFLAGS := -machine virt -cpu cortex-a57 -nographic -m 128M
else ifeq ($(ARCH),x86)
  PLATFORM  ?= pc-bios
  TRIPLE    := i686-unknown-none-elf
  ARCHFLAGS := -march=i686 -mno-mmx -mno-sse -mno-sse2 -msoft-float
  QEMU      := qemu-system-i386
  QEMUFLAGS := -machine pc -nographic -no-reboot -m 128M
else ifeq ($(ARCH),x86_64)
  PLATFORM  ?= efi
  TRIPLE    := x86_64-unknown-windows
  ARCHFLAGS := -mno-red-zone -mno-stack-arg-probe -mno-mmx -mno-sse -mno-sse2 -msoft-float
  OVMF      ?= /usr/share/qemu/edk2-x86_64-code.fd
  QEMU      := qemu-system-x86_64
  QEMUFLAGS := -machine pc -nographic -no-reboot -m 128M -drive if=pflash,format=raw,readonly=on,file=$(OVMF)
else
  $(error Unsupported ARCH=$(ARCH). Supported: riscv64, aarch64, x86, x86_64)
endif

# Per-ISA platform-independent microkernel build dir vs board-specific HAL build dir.
UKERNEL_DIR := build/$(ARCH)/ukernel
UKERNEL_LIB := build/$(ARCH)/libukernel.a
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

UKERNEL_OBJS := \
	$(UKERNEL_DIR)/mem.o \
	$(UKERNEL_DIR)/pmm.o \
	$(UKERNEL_DIR)/main.o

.PHONY: all run test clean

ifeq ($(ARCH),x86_64)

ESP_DIR   := $(BUILD_DIR)/esp
TARGET    := $(ESP_DIR)/EFI/BOOT/BOOTX64.EFI
USER_ELF  := $(BUILD_DIR)/user/hello.elf
USER_BIN  := $(BUILD_DIR)/user/hello.bin

HAL_OBJS := \
	$(BUILD_DIR)/hal/trap.o \
	$(BUILD_DIR)/hal/user_blob.o \
	$(BUILD_DIR)/hal/hal.o

all: $(TARGET)

$(USER_ELF): user/hello/main.cpp include/abi/ring.hpp include/abi/syscall.hpp $(HAL_DIR)/user.ld
	@mkdir -p $(dir $@)
	$(CXX) --target=x86_64-unknown-none-elf -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -msoft-float \
		-ffreestanding -fno-pic -fno-pie -mcmodel=large -Iinclude -Wall -Wextra -Werror \
		-std=c++20 -O2 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit \
		-nostdinc++ -ffunction-sections -fdata-sections -c user/hello/main.cpp -o $(BUILD_DIR)/user/hello.o
	$(LD) -T $(HAL_DIR)/user.ld --gc-sections -nostdlib -o $@ $(BUILD_DIR)/user/hello.o

$(USER_BIN): $(USER_ELF)
	$(OBJCOPY) -O binary $< $@

$(BUILD_DIR)/hal/user_blob.o: $(HAL_DIR)/user_blob.S $(USER_BIN)
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/trap.o: $(HAL_DIR)/trap.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/hal.o: $(HAL_DIR)/hal.cpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET): $(HAL_OBJS) $(UKERNEL_LIB)
	@mkdir -p $(dir $@)
	$(LLDLINK) /subsystem:efi_application /entry:efi_main /nodefaultlib /opt:ref /out:$@ $(HAL_OBJS) $(UKERNEL_LIB)

run: $(TARGET)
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
	$(BUILD_DIR)/hal/hal.o

all: $(TARGET)

$(TARGET): $(HAL_OBJS) $(UKERNEL_LIB) $(BUILD_DIR)/user/hello.o $(HAL_DIR)/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(HAL_OBJS) $(UKERNEL_LIB) $(BUILD_DIR)/user/hello.o

$(BUILD_DIR)/hal/start.o: $(HAL_DIR)/start.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/trap.o: $(HAL_DIR)/trap.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/hal.o: $(HAL_DIR)/hal.cpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/user/hello.o: user/hello/main.cpp include/abi/ring.hpp include/abi/syscall.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

run: $(TARGET)
	$(QEMU) $(QEMUFLAGS) -kernel $(TARGET)

endif

# Platform-independent microkernel archive (built once per ISA).
$(UKERNEL_DIR)/mem.o: ukernel/mem.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_DIR)/pmm.o: ukernel/pmm.cpp ukernel/pmm.hpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_DIR)/main.o: ukernel/main.cpp ukernel/pmm.hpp include/hal/hal.hpp include/abi/ring.hpp include/abi/syscall.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(UKERNEL_LIB): $(UKERNEL_OBJS)
	$(AR) rcs $@ $(UKERNEL_OBJS)

test:
	@bash scripts/test.sh

clean:
	rm -rf build
