# =============================================================================
# FSK (FreeStanding Kernel) - Bare-Metal x86_64 Monolithic OS Build System
# Uses ONLY freestanding_lib (zero host libc, -ffreestanding -nostdlib -nostdinc)
# =============================================================================

CC      := gcc
LD      := ld
AR      := ar
AS      := nasm
OBJCOPY := objcopy
NM      := nm
QEMU    := qemu-system-x86_64

FSLIB_DIR    := ../freestanding_lib
FSLIB_INC    := $(FSLIB_DIR)/include
BUILD_DIR    := build
FSLIB_OBJ    := $(BUILD_DIR)/fslib_obj
FSLIB_LIB    := $(BUILD_DIR)/libfreestanding_kernel.a

# Strict freestanding bare-metal x86_64 kernel flags
KERNEL_CFLAGS := -std=gnu11 -Wall -Wextra -Wshadow -O2 \
                 -ffreestanding -nostdlib -nostdinc -fno-builtin \
                 -fno-stack-protector -fno-asynchronous-unwind-tables \
                 -mno-red-zone -fno-pic -fno-pie -mcmodel=small \
                 -I$(FSLIB_INC) -Iinclude

FSLIB_EXTRA   := -mno-red-zone -fno-pic -fno-pie -mcmodel=small -fno-asynchronous-unwind-tables

ASFLAGS       := -f elf64
LDFLAGS       := -T linker.ld -nostdlib -z max-page-size=0x1000 -z noexecstack

ASM_SRCS := src/arch/boot.asm \
            src/arch/isr_stubs.asm

C_SRCS   := src/arch/gdt.c \
            src/arch/idt.c \
            src/arch/pit.c \
            src/mm/kmem.c \
            src/drivers/vga.c \
            src/drivers/serial.c \
            src/drivers/keyboard.c \
            src/drivers/console.c \
            src/drivers/io_ctrl.c \
            src/fs/vfs.c \
            src/fs/procfs.c \
            src/user/user.c \
            src/sched/sync.c \
            src/sched/proc.c \
            src/sched/ipc.c \
            src/core/klog.c \
            src/core/kmain.c \
            src/shell/commands.c \
            src/shell/shell.c

ASM_OBJS := $(patsubst src/%.asm, $(BUILD_DIR)/obj/%.o, $(ASM_SRCS))
C_OBJS   := $(patsubst src/%.c,   $(BUILD_DIR)/obj/%.o, $(C_SRCS))

FSLIB_SRCS := $(wildcard $(FSLIB_DIR)/src/*.c) $(wildcard $(FSLIB_DIR)/src/ds/*.c)

KERNEL64 := $(BUILD_DIR)/fsk64.elf
KERNEL   := $(BUILD_DIR)/fsk.elf

.PHONY: all clean run run-gui audit

all: $(KERNEL)

$(FSLIB_LIB): $(FSLIB_SRCS) $(wildcard $(FSLIB_INC)/*.h) $(wildcard $(FSLIB_INC)/ds/*.h)
	@mkdir -p $(FSLIB_OBJ)/ds
	$(MAKE) -C $(FSLIB_DIR) \
		CC="$(CC)" AR="$(AR)" \
		OBJDIR="$(abspath $(FSLIB_OBJ))" \
		TARGET="$(abspath $(FSLIB_LIB))" \
		EXTRA_CFLAGS="$(FSLIB_EXTRA)"

$(BUILD_DIR)/obj/%.o: src/%.asm
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD_DIR)/obj/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(KERNEL64): $(ASM_OBJS) $(C_OBJS) $(FSLIB_LIB) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(ASM_OBJS) $(C_OBJS) $(FSLIB_LIB)

# Wrap ELF64 image with ELF32 Multiboot1 container header for direct QEMU -kernel boot
$(KERNEL): $(KERNEL64)
	$(OBJCOPY) -O elf32-i386 $< $@
	@echo "Built bare-metal kernel image: $@"

audit: $(KERNEL64)
	$(NM) -u $(KERNEL64)

run: $(KERNEL)
	$(QEMU) -m 128M -kernel $(KERNEL) -nographic -no-reboot

run-gui: $(KERNEL)
	$(QEMU) -m 128M -kernel $(KERNEL) -serial stdio -no-reboot

clean:
	rm -rf $(BUILD_DIR)
