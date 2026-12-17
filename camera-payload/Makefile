# SPDX-License-Identifier: GPL-2.0-only
#
# Bare-metal AArch64 build for Sony A7R V / CXD90057 (Mira) + CXD90058 (Cetus)
# read-only Fastboot RAM payload (`build/fastboot.bin`).
#
# Supports BOTH `zig cc` (macOS / Linux) AND `aarch64-linux-gnu-gcc` (Linux).

BUILD       := build
TOOLCHAIN   ?= auto
# USB physical port for Fastboot 18d1:4ee0:
#   auto  = Use R5_USB_PORT_TYPEC from include/r5_config.h (default: 1 = Side Type-C)
#   typec = Force Camera side USB Type-C port (USB 2.0 HS 480 Mbps, CC1/CC2 auto-flip)
#   multi = Force Multi 15-pin front-row USB 2.0 (A1/A2/A3/A5)
USB_PORT    ?= auto
# Optional Type-C CC orientation override when using Type-C: auto | cc1 | cc2
TYPEC_CC    ?= auto
EXTRA_CFLAGS ?=

ifeq ($(TOOLCHAIN),auto)
  ifneq ($(shell command -v zig 2>/dev/null),)
    ACTIVE_TC := zig
  else ifneq ($(shell command -v aarch64-linux-gnu-gcc 2>/dev/null),)
    ACTIVE_TC := gcc
  else
    ACTIVE_TC := missing
  endif
else
  ACTIVE_TC := $(TOOLCHAIN)
endif

ifeq ($(ACTIVE_TC),zig)
  CC      := ZIG_GLOBAL_CACHE_DIR=/tmp/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/zig-local-cache zig cc -target aarch64-freestanding-none
  OBJCOPY := ZIG_GLOBAL_CACHE_DIR=/tmp/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/zig-local-cache zig objcopy
  OBJDUMP := $(shell command -v llvm-objdump 2>/dev/null || command -v aarch64-linux-gnu-objdump 2>/dev/null || command -v objdump 2>/dev/null)
  ARCH_FLAGS := -mcpu=generic-neon-fp_armv8
else
  CROSS   ?= aarch64-linux-gnu-
  CC      := $(CROSS)gcc
  OBJCOPY := $(CROSS)objcopy
  OBJDUMP := $(CROSS)objdump
  ARCH_FLAGS := -march=armv8-a+nofp+nosimd -mbranch-protection=none
endif

PORT_CFLAGS :=
ifeq ($(USB_PORT),typec)
  PORT_CFLAGS += -DR5_USB_PORT_TYPEC=1
else ifeq ($(USB_PORT),multi)
  PORT_CFLAGS += -DR5_USB_PORT_TYPEC=0
else ifneq ($(USB_PORT),auto)
  $(error Invalid USB_PORT='$(USB_PORT)' (expected auto, multi, or typec))
endif

ifeq ($(TYPEC_CC),cc1)
  PORT_CFLAGS += -DR5_USB_TYPEC_CC_INIT=0u -DR5_USB_TYPEC_AUTO_FLIP=0
else ifeq ($(TYPEC_CC),cc2)
  PORT_CFLAGS += -DR5_USB_TYPEC_CC_INIT=1u -DR5_USB_TYPEC_AUTO_FLIP=0
else ifneq ($(TYPEC_CC),auto)
  $(error Invalid TYPEC_CC='$(TYPEC_CC)' (expected auto, cc1, or cc2))
endif

CFLAGS := $(ARCH_FLAGS) -mgeneral-regs-only -mstrict-align \
          -ffreestanding -fno-builtin -fno-stack-protector \
          -fno-asynchronous-unwind-tables -fno-unwind-tables \
          -fno-pic -fno-common -ffunction-sections -fdata-sections \
          -Os -std=gnu11 -Wall -Wextra -Werror -Iinclude $(PORT_CFLAGS) $(EXTRA_CFLAGS)

BUILD_FLAGS_SIG := $(ACTIVE_TC)|$(USB_PORT)|$(TYPEC_CC)|$(CFLAGS)

ifneq ($(MAKECMDGOALS),clean)
_FLAGS_SYNC := $(shell \
  if [ -f '$(BUILD)/.cflags.stamp' ]; then \
    cur=$$(cat '$(BUILD)/.cflags.stamp'); \
    if [ "$$cur" != '$(BUILD_FLAGS_SIG)' ]; then \
      rm -f $(BUILD)/*.o $(BUILD)/cetus_agent.elf $(BUILD)/cetus_agent.bin \
            $(BUILD)/cetus_blob.S $(BUILD)/fastboot.elf $(BUILD)/fastboot.bin \
            $(BUILD)/.cflags.stamp; \
    fi; \
  fi)
endif

LDFLAGS_BASE := -nostdlib -Wl,--gc-sections -Wl,--build-id=none

CETUS_OBJS := $(BUILD)/cetus_entry.o $(BUILD)/cetus_agent.o
MIRA_SRCS  := $(sort $(wildcard src/*.c))
MIRA_OBJS  := $(BUILD)/mira_entry.o $(BUILD)/cetus_blob.o \
              $(patsubst src/%.c,$(BUILD)/%.o,$(MIRA_SRCS))

.PHONY: all clean check-toolchain verify

all: check-toolchain $(BUILD)/fastboot.bin verify

check-toolchain:
	@if [ "$(ACTIVE_TC)" = "missing" ]; then \
		echo "ERROR: Install 'zig' (macOS/Linux) or 'aarch64-linux-gnu-gcc' (Linux) to build camera-payload."; \
		exit 1; \
	fi

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/.cflags.stamp: | $(BUILD)
	@printf '%s\n' '$(BUILD_FLAGS_SIG)' > $@

$(BUILD)/cetus_entry.o: cetus/entry.S $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/cetus_agent.o: cetus/agent.c $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/cetus_agent.elf: $(CETUS_OBJS) cetus/cetus.ld
	$(CC) -Wl,-T,cetus/cetus.ld $(LDFLAGS_BASE) -o $@ $(CETUS_OBJS)

$(BUILD)/cetus_agent.bin: $(BUILD)/cetus_agent.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

$(BUILD)/cetus_blob.S: $(BUILD)/cetus_agent.bin
	@printf '.section .rodata, "a", @progbits\n.balign 8\n.global r5_cetus_agent_start\nr5_cetus_agent_start:\n.incbin "%s"\n.global r5_cetus_agent_end\nr5_cetus_agent_end:\n' "$<" > $@

$(BUILD)/cetus_blob.o: $(BUILD)/cetus_blob.S $(BUILD)/cetus_agent.bin
	$(CC) -c -o $@ $<

$(BUILD)/mira_entry.o: src/entry.S $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/%.o: src/%.c include/r5_config.h include/r5_hw.h include/r5_payload.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/fastboot.elf: $(MIRA_OBJS) mira.ld
	$(CC) -Wl,-T,mira.ld $(LDFLAGS_BASE) -o $@ $(MIRA_OBJS)

$(BUILD)/fastboot.bin: $(BUILD)/fastboot.elf
	$(OBJCOPY) -O binary $< $@

verify: $(BUILD)/fastboot.elf $(BUILD)/cetus_agent.elf $(BUILD)/fastboot.bin
	@sig=$$(od -An -tx1 -N4 $(BUILD)/fastboot.elf | tr -d ' \n'); \
	 mach=$$(od -An -tx1 -j18 -N2 $(BUILD)/fastboot.elf | tr -d ' \n'); \
	 entry=$$(od -An -tx1 -j24 -N8 $(BUILD)/fastboot.elf | tr -d ' \n'); \
	 sz=$$(wc -c < $(BUILD)/fastboot.bin | tr -d ' '); \
	 if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ]; then \
		echo "ERROR: Invalid AArch64 ELF header (sig=$$sig mach=$$mach entry=$$entry)"; exit 1; \
	 fi; \
	 if [ "$$sz" -le 0 ] || [ "$$sz" -gt 65536 ]; then \
		echo "ERROR: fastboot.bin ($$sz bytes) exceeds 64 KiB eSRAM"; exit 1; \
	 fi; \
	 if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 for elf in $(BUILD)/fastboot.elf $(BUILD)/cetus_agent.elf; do \
		dis_tmp=$$(mktemp); \
		if ! $(OBJDUMP) -d "$$elf" > "$$dis_tmp"; then \
			rm -f "$$dis_tmp"; echo "ERROR: $(OBJDUMP) -d $$elf failed"; exit 1; \
		fi; \
		fp_hits=$$(awk '/^[[:space:]]*[0-9a-f]+:/ { sub(/^[[:space:]]*[0-9a-f]+:[[:space:]]+[0-9a-f]+[[:space:]]+/, ""); if ($$0 ~ /(^|[[:space:],{\[])([vq][0-9]+|[dsbh][0-9]+[,\]])|^(fmov|movi|ld1|st1|dup|fmla|fadd|fsub|fmul|fdiv)[[:space:]]/) print }' "$$dis_tmp" | wc -l | tr -d ' '); \
		rm -f "$$dis_tmp"; \
		if [ "$$fp_hits" != "0" ]; then \
			echo "ERROR: $$elf contains $$fp_hits FP/ASIMD instructions (forbidden in MMU-off bare-metal)"; \
			exit 1; \
		fi; \
	 done; \
	 LC_ALL=C grep -q 'fastboot ready' $(BUILD)/fastboot.bin || { echo "ERROR: missing fastboot ready banner"; exit 1; }; \
	 LC_ALL=C grep -q '\[cetus\] hello uart!' $(BUILD)/fastboot.bin || { echo "ERROR: missing cetus banner"; exit 1; }; \
	 if LC_ALL=C grep -q 'usb port typec' $(BUILD)/fastboot.bin; then \
		actual_port=typec; \
	 else \
		actual_port=multi; \
	 fi; \
	 if [ "$(USB_PORT)" = "typec" ] && [ "$$actual_port" != "typec" ]; then \
		echo "ERROR: USB_PORT=typec requested but $(BUILD)/fastboot.bin lacks Type-C marker"; exit 1; \
	 fi; \
	 if [ "$(USB_PORT)" = "multi" ] && [ "$$actual_port" != "multi" ]; then \
		echo "ERROR: USB_PORT=multi requested but $(BUILD)/fastboot.bin contains Type-C marker"; exit 1; \
	 fi; \
	 port_info="usb_port=$$actual_port"; \
	 if [ "$$actual_port" = "typec" ]; then port_info="$$port_info, typec_cc=$(TYPEC_CC)"; fi; \
	 echo "Built $(BUILD)/fastboot.bin ($$sz bytes <= 65536 B eSRAM, 0 FP/NEON insns, AArch64 entry 0xFE020000, $$port_info, toolchain=$(ACTIVE_TC))"

clean:
	rm -rf $(BUILD)
