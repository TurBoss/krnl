ARCH ?= riscv64

ifeq ($(ARCH),riscv64)
  PLATFORM  ?= qemu-virt
  TRIPLE    := riscv64-unknown-none-elf
  ARCHFLAGS := -march=rv64imac -mabi=lp64 -mcmodel=medany
  QEMU      := qemu-system-riscv64
  QEMUFLAGS := -machine virt -nographic -bios default -m 128M
else ifeq ($(ARCH),x86)
  PLATFORM  ?= pc-bios
  TRIPLE    := i686-unknown-none-elf
  ARCHFLAGS := -march=i686 -mno-mmx -mno-sse -mno-sse2 -msoft-float
  QEMU      := qemu-system-i386
  QEMUFLAGS := -machine pc -nographic -no-reboot -m 128M
else
  $(error Unsupported ARCH=$(ARCH). Supported: riscv64, x86)
endif

BUILD_DIR := build/$(ARCH)-$(PLATFORM)
HAL_DIR   := hal/$(ARCH)/$(PLATFORM)
TARGET    := $(BUILD_DIR)/krnl.elf

CXX := clang++
AS  := clang
LD  := ld.lld

COMMON_FLAGS := \
	--target=$(TRIPLE) \
	$(ARCHFLAGS) \
	-ffreestanding \
	-fno-pic \
	-fno-pie \
	-Iinclude \
	-Wall -Wextra -Werror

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

LDFLAGS := \
	-T $(HAL_DIR)/linker.ld \
	--gc-sections \
	-nostdlib

OBJS := \
	$(BUILD_DIR)/hal/start.o \
	$(BUILD_DIR)/hal/trap.o \
	$(BUILD_DIR)/hal/hal.o \
	$(BUILD_DIR)/ukernel/mem.o \
	$(BUILD_DIR)/ukernel/main.o \
	$(BUILD_DIR)/user/hello.o

.PHONY: all run clean

all: $(TARGET)

$(TARGET): $(OBJS) $(HAL_DIR)/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

$(BUILD_DIR)/hal/start.o: $(HAL_DIR)/start.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/trap.o: $(HAL_DIR)/trap.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/hal/hal.o: $(HAL_DIR)/hal.cpp include/hal/hal.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/ukernel/mem.o: ukernel/mem.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/ukernel/main.o: ukernel/main.cpp include/hal/hal.hpp include/abi/ring.hpp include/abi/syscall.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/user/hello.o: user/hello/main.cpp include/abi/ring.hpp include/abi/syscall.hpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

run: $(TARGET)
	$(QEMU) $(QEMUFLAGS) -kernel $(TARGET)

clean:
	rm -rf build
