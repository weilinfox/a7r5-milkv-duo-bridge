# SPDX-License-Identifier: GPL-2.0-only
#
# Bare-metal AArch64 build for Sony A7R V / CXD90057 (Mira) + CXD90058 (Cetus)
# read-only Fastboot RAM payload (`build/fastboot.bin`).
#
# Supports BOTH `zig cc` (macOS / Linux) AND `aarch64-linux-gnu-gcc` (Linux).

BUILD       := build
HOST_CC     ?= cc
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
  LINUX_CC := ZIG_GLOBAL_CACHE_DIR=/tmp/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/zig-local-cache zig cc -target aarch64-linux-none
  OBJCOPY := ZIG_GLOBAL_CACHE_DIR=/tmp/zig-cache ZIG_LOCAL_CACHE_DIR=/tmp/zig-local-cache zig objcopy
  OBJDUMP := $(shell command -v llvm-objdump 2>/dev/null || command -v aarch64-linux-gnu-objdump 2>/dev/null || command -v objdump 2>/dev/null)
  ARCH_FLAGS := -mcpu=generic-neon-fp_armv8
else
  CROSS   ?= aarch64-linux-gnu-
  CC      := $(CROSS)gcc
  LINUX_CC := $(CROSS)gcc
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

# Chainloader compile-time options (`make chainload`):
#   CHAINLOAD_SKIP_WBI2=1  Force COLD_BOOT in RAM without touching nflasha5
#   CHAINLOAD_UART_LOG=0   Optionally force loader_emmc UART debug level 6
#   CHAINLOAD_CETUS_LOG=0  Emit Multi-port UART progress banners (default follows DUAL_CHIP=0)
CHAINLOAD_SKIP_WBI2   ?= 1
CHAINLOAD_UART_LOG    ?= 0
CHAINLOAD_DUAL_CHIP   ?= 0
CHAINLOAD_CETUS_LOG   ?= $(CHAINLOAD_DUAL_CHIP)
CHAINLOAD_RESET_CETUS ?= 0

CFLAGS := $(ARCH_FLAGS) -mgeneral-regs-only -mstrict-align \
          -ffreestanding -fno-builtin -fno-stack-protector \
          -fno-asynchronous-unwind-tables -fno-unwind-tables \
          -fno-pic -fno-common -ffunction-sections -fdata-sections \
          -Oz -std=gnu11 -Wall -Wextra -Werror -Iinclude $(PORT_CFLAGS) $(EXTRA_CFLAGS)

CHAINLOAD_CFLAGS := $(CFLAGS) \
                    -DR5_CHAINLOAD_SKIP_WBI2=$(CHAINLOAD_SKIP_WBI2) \
                    -DR5_CHAINLOAD_UART_LOG=$(CHAINLOAD_UART_LOG) \
                    -DR5_CHAINLOAD_DUAL_CHIP=$(CHAINLOAD_DUAL_CHIP) \
                    -DR5_CHAINLOAD_CETUS_LOG=$(CHAINLOAD_CETUS_LOG) \
                    -DR5_CHAINLOAD_RESET_CETUS=$(CHAINLOAD_RESET_CETUS)

OPENGATE_CFLAGS := $(CHAINLOAD_CFLAGS)

BUILD_FLAGS_SIG := $(ACTIVE_TC)|$(USB_PORT)|$(TYPEC_CC)|$(CHAINLOAD_SKIP_WBI2)|$(CHAINLOAD_UART_LOG)|$(CHAINLOAD_DUAL_CHIP)|$(CHAINLOAD_CETUS_LOG)|$(CHAINLOAD_RESET_CETUS)|$(CFLAGS)

ifneq ($(MAKECMDGOALS),clean)
_FLAGS_SYNC := $(shell \
  if [ -f '$(BUILD)/.cflags.stamp' ]; then \
    cur=$$(cat '$(BUILD)/.cflags.stamp'); \
    if [ "$$cur" != '$(BUILD_FLAGS_SIG)' ]; then \
      rm -f $(BUILD)/*.o $(BUILD)/cetus_agent.elf $(BUILD)/cetus_agent.bin \
            $(BUILD)/cetus_blob.S $(BUILD)/cetus_cl.elf $(BUILD)/cetus_cl.bin \
            $(BUILD)/cetus_cl_blob.S $(BUILD)/fastboot.elf $(BUILD)/fastboot.bin \
            $(BUILD)/chainload.elf $(BUILD)/chainload.bin \
            $(BUILD)/opengate_raw.elf $(BUILD)/opengate_raw.bin \
            $(BUILD)/opengate_raw.lzma $(BUILD)/opengate_lzma_blob.S \
            $(BUILD)/opengate_mvp1.elf $(BUILD)/opengate_mvp1.bin \
            $(BUILD)/opengate_reset_bc0015.elf $(BUILD)/opengate_reset_bc0015.bin \
            $(BUILD)/regmatrix_probe_p5_46.elf $(BUILD)/regmatrix_probe_p5_46.bin \
            $(BUILD)/regmatrix_probe_p6_44.elf $(BUILD)/regmatrix_probe_p6_44.bin \
            $(BUILD)/regmatrix_probe_p7_43.elf $(BUILD)/regmatrix_probe_p7_43.bin \
            $(BUILD)/winwv_probe_p1_center.elf $(BUILD)/winwv_probe_p1_center.bin \
            $(BUILD)/winwv_probe_p2a_top_zaf.elf $(BUILD)/winwv_probe_p2a_top_zaf.bin \
            $(BUILD)/winwv_probe_p2b_top_nozaf.elf $(BUILD)/winwv_probe_p2b_top_nozaf.bin \
            $(BUILD)/winwv_probe_p3a_bot_zaf.elf $(BUILD)/winwv_probe_p3a_bot_zaf.bin \
            $(BUILD)/winwv_probe_p3b_bot_nozaf.elf $(BUILD)/winwv_probe_p3b_bot_nozaf.bin \
            $(BUILD)/planb_p2_pdaf.elf $(BUILD)/planb_p2_pdaf.bin \
            $(BUILD)/planb_p2_h2800.elf $(BUILD)/planb_p2_h2800.bin \
            $(BUILD)/planb_p2_h3168.elf $(BUILD)/planb_p2_h3168.bin \
            $(BUILD)/planb_p2b_h2800.elf $(BUILD)/planb_p2b_h2800.bin \
            $(BUILD)/planb_p2b_h3168.elf $(BUILD)/planb_p2b_h3168.bin \
            $(BUILD)/planb_p2b_h3168_r19_2d.elf $(BUILD)/planb_p2b_h3168_r19_2d.bin \
            $(BUILD)/sfx_lzma.o $(BUILD)/sfx_lzma_host \
            $(BUILD)/og_patch.elf $(BUILD)/og_patch.elf.raw $(BUILD)/og_patch_blob.S \
            $(BUILD)/.cflags.stamp; \
    fi; \
  fi)
endif

LDFLAGS_BASE := -nostdlib -Wl,--gc-sections -Wl,--build-id=none

CETUS_OBJS    := $(BUILD)/cetus_entry.o $(BUILD)/cetus_agent.o
CETUS_CL_OBJS := $(BUILD)/cetus_entry.o $(BUILD)/cetus_cl_agent.o
MIRA_SRCS     := $(sort $(wildcard src/*.c))
MIRA_OBJS     := $(BUILD)/mira_entry.o $(BUILD)/cetus_blob.o \
                 $(patsubst src/%.c,$(BUILD)/%.o,$(MIRA_SRCS))

CETUS_CL_LINK_OBJS :=
ifneq ($(filter-out 0,$(CHAINLOAD_DUAL_CHIP) $(CHAINLOAD_CETUS_LOG) $(CHAINLOAD_RESET_CETUS)),)
  CETUS_CL_LINK_OBJS := $(BUILD)/cetus_cl_blob.o $(BUILD)/cetus_link.o
endif

CHAINLOAD_OBJS := $(BUILD)/mira_entry.o $(CETUS_CL_LINK_OBJS) \
                  $(BUILD)/chainload_main.o $(BUILD)/soc_basic.o \
                  $(BUILD)/emmc_sdhci.o $(BUILD)/crypto_spacc.o

OPENGATE_OBJS  := $(BUILD)/mira_entry.o $(CETUS_CL_LINK_OBJS) \
                  $(BUILD)/og_patch_blob.o $(BUILD)/opengate_main.o \
                  $(BUILD)/soc_basic.o $(BUILD)/emmc_sdhci.o \
                  $(BUILD)/crypto_spacc.o

RESET_BC0015_OBJS := $(BUILD)/mira_entry.o $(BUILD)/reset_bc0015.o \
                     $(BUILD)/soc_basic.o $(BUILD)/emmc_sdhci.o \
                     $(BUILD)/crypto_spacc.o

REGMAT_COMMON_OBJS := $(BUILD)/mira_entry.o $(BUILD)/soc_basic.o \
                      $(BUILD)/emmc_sdhci.o $(BUILD)/crypto_spacc.o
REGMAT_PROBE_BINS  := $(BUILD)/regmatrix_probe_p5_46.bin \
                      $(BUILD)/regmatrix_probe_p6_44.bin \
                      $(BUILD)/regmatrix_probe_p7_43.bin
REGMAT_PROBE_ELFS  := $(BUILD)/regmatrix_probe_p5_46.elf \
                      $(BUILD)/regmatrix_probe_p6_44.elf \
                      $(BUILD)/regmatrix_probe_p7_43.elf

WINWV_PROBE_BINS   := $(BUILD)/winwv_probe_p1_center.bin \
                      $(BUILD)/winwv_probe_p2a_top_zaf.bin \
                      $(BUILD)/winwv_probe_p2b_top_nozaf.bin \
                      $(BUILD)/winwv_probe_p3a_bot_zaf.bin \
                      $(BUILD)/winwv_probe_p3b_bot_nozaf.bin
WINWV_PROBE_ELFS   := $(BUILD)/winwv_probe_p1_center.elf \
                      $(BUILD)/winwv_probe_p2a_top_zaf.elf \
                      $(BUILD)/winwv_probe_p2b_top_nozaf.elf \
                      $(BUILD)/winwv_probe_p3a_bot_zaf.elf \
                      $(BUILD)/winwv_probe_p3b_bot_nozaf.elf

PLANB_P2_BINS      := $(BUILD)/planb_p2_pdaf.bin \
                      $(BUILD)/planb_p2_h2800.bin \
                      $(BUILD)/planb_p2_h3168.bin \
                      $(BUILD)/planb_p2b_h2800.bin \
                      $(BUILD)/planb_p2b_h3168.bin \
                      $(BUILD)/planb_p2b_h3168_r19_2d.bin \
                      $(BUILD)/planb_p2c_h3168.bin
PLANB_P2_ELFS      := $(BUILD)/planb_p2_pdaf.elf \
                      $(BUILD)/planb_p2_h2800.elf \
                      $(BUILD)/planb_p2_h3168.elf \
                      $(BUILD)/planb_p2b_h2800.elf \
                      $(BUILD)/planb_p2b_h3168.elf \
                      $(BUILD)/planb_p2b_h3168_r19_2d.elf \
                      $(BUILD)/planb_p2c_h3168.elf

.PHONY: all chainload opengate reset-bc0015 regmatrix-probe winwv-probe planb-p2-probe clean check-toolchain \
        verify verify-chainload verify-opengate verify-reset-bc0015 verify-regmatrix-probe verify-winwv-probe verify-planb-p2-probe

all: check-toolchain $(BUILD)/fastboot.bin verify

chainload: check-toolchain $(BUILD)/chainload.bin verify-chainload

opengate: check-toolchain $(BUILD)/opengate_mvp1.bin verify-opengate

reset-bc0015: check-toolchain $(BUILD)/opengate_reset_bc0015.bin verify-reset-bc0015

regmatrix-probe: check-toolchain $(REGMAT_PROBE_BINS) verify-regmatrix-probe

winwv-probe: check-toolchain $(WINWV_PROBE_BINS) verify-winwv-probe

planb-p2-probe: check-toolchain $(PLANB_P2_BINS) verify-planb-p2-probe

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
	@printf '.section .rodata.r5_cetus_agent, "a", %%progbits\n.balign 8\n.global r5_cetus_agent_start\nr5_cetus_agent_start:\n.incbin "%s"\n.global r5_cetus_agent_end\nr5_cetus_agent_end:\n' "$<" > $@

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

$(BUILD)/cetus_cl_agent.o: cetus/chainload_agent.c $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CHAINLOAD_CFLAGS) -c -o $@ $<

$(BUILD)/cetus_cl.elf: $(CETUS_CL_OBJS) cetus/cetus.ld
	$(CC) -Wl,-T,cetus/cetus.ld $(LDFLAGS_BASE) -o $@ $(CETUS_CL_OBJS)

$(BUILD)/cetus_cl.bin: $(BUILD)/cetus_cl.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

$(BUILD)/cetus_cl_blob.S: $(BUILD)/cetus_cl.bin
	@printf '.section .rodata.r5_cetus_cl_agent, "a", %%progbits\n.balign 8\n.global r5_cetus_agent_start\nr5_cetus_agent_start:\n.incbin "%s"\n.global r5_cetus_agent_end\nr5_cetus_agent_end:\n' "$<" > $@

$(BUILD)/cetus_cl_blob.o: $(BUILD)/cetus_cl_blob.S $(BUILD)/cetus_cl.bin
	$(CC) -c -o $@ $<

$(BUILD)/chainload_main.o: chainload/main.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CHAINLOAD_CFLAGS) -c -o $@ $<

$(BUILD)/chainload.elf: $(CHAINLOAD_OBJS) mira.ld
	$(CC) -Wl,-T,mira.ld $(LDFLAGS_BASE) -o $@ $(CHAINLOAD_OBJS)

$(BUILD)/chainload.bin: $(BUILD)/chainload.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

$(BUILD)/og_patch.elf: opengate/og_patch.c opengate/og_patch.ld | $(BUILD)
	$(LINUX_CC) -Oz -ffreestanding -fno-builtin -fno-stack-protector \
		-fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pic -fno-pie \
		-nostdlib -Wl,-T,opengate/og_patch.ld -Wl,--gc-sections \
		-Wl,--build-id=none -Wl,--nmagic -Wl,-s \
		-Wall -Wextra -Werror -o $@.raw opengate/og_patch.c
	@python3 -c 'import struct,sys; b=bytearray(open(sys.argv[1],"rb").read()); \
	 phoff,=struct.unpack_from("<Q",b,32); p_off,p_filesz=struct.unpack_from("<QQ",b,phoff+8)[0],struct.unpack_from("<Q",b,phoff+32)[0]; \
	 struct.pack_into("<Q",b,40,0); struct.pack_into("<HH",b,60,0,0); \
	 open(sys.argv[2],"wb").write(b[:p_off+p_filesz])' $@.raw $@
	@rm -f $@.raw
	@chmod 755 $@

$(BUILD)/og_patch_blob.S: $(BUILD)/og_patch.elf
	@printf '.section .rodata.r5_og_patch, "a", %%progbits\n.balign 8\n.global r5_og_patch_start\nr5_og_patch_start:\n.incbin "%s"\n.global r5_og_patch_end\nr5_og_patch_end:\n' "$<" > $@

$(BUILD)/og_patch_blob.o: $(BUILD)/og_patch_blob.S $(BUILD)/og_patch.elf
	$(CC) -c -o $@ $<

$(BUILD)/opengate_main.o: chainload/main.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(OPENGATE_CFLAGS) -DR5_OPENGATE_MVP1=1 -c -o $@ $<

$(BUILD)/opengate_raw.elf: $(OPENGATE_OBJS) opengate/mira_raw.ld
	$(CC) -Wl,-T,opengate/mira_raw.ld $(LDFLAGS_BASE) -o $@ $(OPENGATE_OBJS)

$(BUILD)/opengate_raw.bin: $(BUILD)/opengate_raw.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

$(BUILD)/opengate_raw.lzma: $(BUILD)/opengate_raw.bin opengate/lzma_pack.py
	python3 opengate/lzma_pack.py $< $@

$(BUILD)/opengate_lzma_blob.S: $(BUILD)/opengate_raw.lzma
	@printf '.section .rodata, "a", @progbits\n.balign 4\n.global r5_og_lzma_hdr\nr5_og_lzma_hdr:\n.incbin "%s"\n' "$<" > $@

$(BUILD)/opengate_lzma_blob.o: $(BUILD)/opengate_lzma_blob.S $(BUILD)/opengate_raw.lzma
	$(CC) -c -o $@ $<

$(BUILD)/sfx_stub.o: opengate/sfx_stub.S $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/sfx_lzma.o: opengate/sfx_lzma.c $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -Oz -c -o $@ $<

$(BUILD)/sfx_lzma_host: opengate/sfx_lzma.c | $(BUILD)
	$(HOST_CC) -O2 -Wall -Wextra -Werror -DR5_LZMA_HOST_TEST -o $@ $<

$(BUILD)/opengate_mvp1.elf: $(BUILD)/sfx_stub.o $(BUILD)/sfx_lzma.o $(BUILD)/opengate_lzma_blob.o opengate/sfx.ld
	$(CC) -Wl,-T,opengate/sfx.ld $(LDFLAGS_BASE) -o $@ $(BUILD)/sfx_stub.o $(BUILD)/sfx_lzma.o $(BUILD)/opengate_lzma_blob.o

$(BUILD)/opengate_mvp1.bin: $(BUILD)/opengate_mvp1.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

# Standalone single-purpose 0x00BC0015 / 0x00BC001C recovery payload
# (strictly isolated from all/chainload/opengate; zero Open Gate / av-cam / initrd patches)
$(BUILD)/reset_bc0015.o: chainload/reset_bc0015.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/opengate_reset_bc0015.elf: $(RESET_BC0015_OBJS) mira.ld
	$(CC) -Wl,-T,mira.ld $(LDFLAGS_BASE) -o $@ $(RESET_BC0015_OBJS)

$(BUILD)/opengate_reset_bc0015.bin: $(BUILD)/opengate_reset_bc0015.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

# Standalone pure-RAM RegMatrix col=11 sensor mode probes (P=5/6/7: 0x46/0x44/0x43)
# Strictly excluded from all/chainload/opengate; zero Backup NVRAM writes, zero code caves.
$(BUILD)/regmatrix_probe_p5_46.o: chainload/regmatrix_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_REG0001=0x46u -c -o $@ $<

$(BUILD)/regmatrix_probe_p6_44.o: chainload/regmatrix_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_REG0001=0x44u -c -o $@ $<

$(BUILD)/regmatrix_probe_p7_43.o: chainload/regmatrix_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_REG0001=0x43u -c -o $@ $<

$(BUILD)/regmatrix_probe_%.elf: $(BUILD)/regmatrix_probe_%.o $(REGMAT_COMMON_OBJS) mira.ld
	$(CC) -Wl,-T,mira.ld $(LDFLAGS_BASE) -o $@ $< $(REGMAT_COMMON_OBJS)

$(BUILD)/regmatrix_probe_%.bin: $(BUILD)/regmatrix_probe_%.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

# Standalone pure-RAM RegMatrix col=11 (Reg 0x0001 = 0x45 untouched) vertical window shift probes
# Strictly excluded from all/chainload/opengate; zero Backup NVRAM writes, zero code caves.
$(BUILD)/winwv_probe_p1_center.o: chainload/winwv_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_R05=0x05u -DPROBE_WINWV_ST=0x0239u -DPROBE_WINWV_SZ=0x0543u -DPROBE_CLEAR_ZAF=0u -c -o $@ $<

$(BUILD)/winwv_probe_p2a_top_zaf.o: chainload/winwv_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_R05=0x05u -DPROBE_WINWV_ST=0x0049u -DPROBE_WINWV_SZ=0x0543u -DPROBE_CLEAR_ZAF=0u -c -o $@ $<

$(BUILD)/winwv_probe_p2b_top_nozaf.o: chainload/winwv_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_R05=0x01u -DPROBE_WINWV_ST=0x0049u -DPROBE_WINWV_SZ=0x0543u -DPROBE_CLEAR_ZAF=1u -c -o $@ $<

$(BUILD)/winwv_probe_p3a_bot_zaf.o: chainload/winwv_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_R05=0x05u -DPROBE_WINWV_ST=0x0429u -DPROBE_WINWV_SZ=0x0543u -DPROBE_CLEAR_ZAF=0u -c -o $@ $<

$(BUILD)/winwv_probe_p3b_bot_nozaf.o: chainload/winwv_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_R05=0x01u -DPROBE_WINWV_ST=0x0429u -DPROBE_WINWV_SZ=0x0543u -DPROBE_CLEAR_ZAF=1u -c -o $@ $<

$(BUILD)/winwv_probe_%.elf: $(BUILD)/winwv_probe_%.o $(REGMAT_COMMON_OBJS) mira.ld
	$(CC) -Wl,-T,mira.ld $(LDFLAGS_BASE) -o $@ $< $(REGMAT_COMMON_OBJS)

$(BUILD)/winwv_probe_%.bin: $(BUILD)/winwv_probe_%.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

# Standalone pure-RAM Plan B Phase-2 PDAF-sync & vertical height expansion probes
# Strictly excluded from all/chainload/opengate; zero Backup NVRAM writes, zero code caves.
$(BUILD)/planb_p2_pdaf.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=0 -c -o $@ $<

$(BUILD)/planb_p2_h2800.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=1 -c -o $@ $<

$(BUILD)/planb_p2_h3168.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=2 -c -o $@ $<

$(BUILD)/planb_p2b_h2800.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=1 -DPROBE_SQUASH=1 -c -o $@ $<

$(BUILD)/planb_p2b_h3168.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=2 -DPROBE_SQUASH=1 -c -o $@ $<

$(BUILD)/planb_p2b_h3168_r19_2d.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=2 -DPROBE_SQUASH=1 -DPROBE_REG19_VAL=0x2Du -c -o $@ $<

$(BUILD)/planb_p2c_h3168.o: chainload/planb_p2_probe.c include/r5_config.h include/r5_hw.h include/r5_payload.h include/r5_fw400_abi.h $(BUILD)/.cflags.stamp | $(BUILD)
	$(CC) $(CFLAGS) -DPROBE_MODE=2 -DPROBE_SQUASH=1 -DPROBE_P2C_FULL=1 -c -o $@ $<

$(BUILD)/planb_p2%.elf: $(BUILD)/planb_p2%.o $(REGMAT_COMMON_OBJS) mira.ld
	$(CC) -Wl,-T,mira.ld $(LDFLAGS_BASE) -o $@ $< $(REGMAT_COMMON_OBJS)

$(BUILD)/planb_p2%.bin: $(BUILD)/planb_p2%.elf
	$(OBJCOPY) -O binary $< $@
	@sz=$$(wc -c < $@ | tr -d ' '); pad=$$(((4 - (sz % 4)) % 4)); \
	 if [ $$pad -gt 0 ]; then dd if=/dev/zero bs=1 count=$$pad >> $@ 2>/dev/null; fi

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

verify-chainload: $(BUILD)/chainload.elf $(BUILD)/cetus_cl.elf $(BUILD)/chainload.bin
	@sig=$$(od -An -tx1 -N4 $(BUILD)/chainload.elf | tr -d ' \n'); \
	 mach=$$(od -An -tx1 -j18 -N2 $(BUILD)/chainload.elf | tr -d ' \n'); \
	 entry=$$(od -An -tx1 -j24 -N8 $(BUILD)/chainload.elf | tr -d ' \n'); \
	 sz=$$(wc -c < $(BUILD)/chainload.bin | tr -d ' '); \
	 if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ]; then \
		echo "ERROR: Invalid AArch64 ELF header for chainload.elf (sig=$$sig mach=$$mach entry=$$entry)"; exit 1; \
	 fi; \
	 if [ "$$sz" -le 0 ] || [ "$$sz" -gt 65536 ]; then \
		echo "ERROR: chainload.bin ($$sz bytes) exceeds 64 KiB eSRAM"; exit 1; \
	 fi; \
	 if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 for elf in $(BUILD)/chainload.elf $(BUILD)/cetus_cl.elf; do \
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
	 echo "Built $(BUILD)/chainload.bin ($$sz bytes <= 65536 B eSRAM, 0 FP/NEON insns, AArch64 entry 0xFE020000, dual_chip=$(CHAINLOAD_DUAL_CHIP), skip_wbi2=$(CHAINLOAD_SKIP_WBI2), uart_log=$(CHAINLOAD_UART_LOG), toolchain=$(ACTIVE_TC))"

verify-opengate: $(BUILD)/opengate_mvp1.elf $(BUILD)/opengate_raw.elf $(BUILD)/cetus_cl.elf $(BUILD)/opengate_mvp1.bin $(BUILD)/og_patch.elf $(BUILD)/sfx_lzma_host $(BUILD)/opengate_raw.lzma $(BUILD)/opengate_raw.bin
	@$(BUILD)/sfx_lzma_host $(BUILD)/opengate_raw.lzma $(BUILD)/opengate_raw.bin
	@sig=$$(od -An -tx1 -N4 $(BUILD)/opengate_mvp1.elf | tr -d ' \n'); \
	 mach=$$(od -An -tx1 -j18 -N2 $(BUILD)/opengate_mvp1.elf | tr -d ' \n'); \
	 entry=$$(od -An -tx1 -j24 -N8 $(BUILD)/opengate_mvp1.elf | tr -d ' \n'); \
	 raw_entry=$$(od -An -tx1 -j24 -N8 $(BUILD)/opengate_raw.elf | tr -d ' \n'); \
	 sz=$$(wc -c < $(BUILD)/opengate_mvp1.bin | tr -d ' '); \
	 rawsz=$$(wc -c < $(BUILD)/opengate_raw.bin | tr -d ' '); \
	 ogsz=$$(wc -c < $(BUILD)/og_patch.elf | tr -d ' '); \
	 if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ] || [ "$$raw_entry" != "008002fe00000000" ]; then \
		echo "ERROR: Invalid AArch64 ELF header for opengate_mvp1/raw.elf"; exit 1; \
	 fi; \
	 if [ "$$sz" -le 0 ] || [ "$$sz" -gt 7200 ]; then \
		echo "ERROR: opengate_mvp1.bin ($$sz bytes) exceeds 7200 B Cetus 3.0s SPI timeout budget"; exit 1; \
	 fi; \
	 if [ "$$rawsz" -le 0 ] || [ "$$rawsz" -gt 65536 ]; then \
		echo "ERROR: opengate_raw.bin ($$rawsz bytes) exceeds eSRAM"; exit 1; \
	 fi; \
	 if [ "$$ogsz" -le 0 ] || [ "$$ogsz" -gt 2048 ]; then \
		echo "ERROR: og_patch.elf ($$ogsz bytes) exceeds 2048 B initrd slot"; exit 1; \
	 fi; \
	 if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 for elf in $(BUILD)/opengate_mvp1.elf $(BUILD)/opengate_raw.elf $(BUILD)/cetus_cl.elf; do \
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
	 echo "Built $(BUILD)/opengate_mvp1.bin ($$sz B LZMA1 <= 7200 B Cetus SPI budget, raw=$$rawsz B @0xFE028000, og_patch=$$ogsz B <= 2048 B, 0 FP/NEON insns, host LZMA1 verified, entry 0xFE020000, toolchain=$(ACTIVE_TC))"

verify-reset-bc0015: $(BUILD)/opengate_reset_bc0015.elf $(BUILD)/opengate_reset_bc0015.bin
	@sig=$$(od -An -tx1 -N4 $(BUILD)/opengate_reset_bc0015.elf | tr -d ' \n'); \
	 mach=$$(od -An -tx1 -j18 -N2 $(BUILD)/opengate_reset_bc0015.elf | tr -d ' \n'); \
	 entry=$$(od -An -tx1 -j24 -N8 $(BUILD)/opengate_reset_bc0015.elf | tr -d ' \n'); \
	 sz=$$(wc -c < $(BUILD)/opengate_reset_bc0015.bin | tr -d ' '); \
	 if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ]; then \
		echo "ERROR: Invalid AArch64 ELF header for opengate_reset_bc0015.elf (sig=$$sig mach=$$mach entry=$$entry)"; exit 1; \
	 fi; \
	 if [ "$$sz" -le 0 ] || [ "$$sz" -gt 7200 ]; then \
		echo "ERROR: opengate_reset_bc0015.bin ($$sz bytes) exceeds 7200 B Cetus 3.0s SPI timeout budget"; exit 1; \
	 fi; \
	 if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 dis_tmp=$$(mktemp); \
	 if ! $(OBJDUMP) -d $(BUILD)/opengate_reset_bc0015.elf > "$$dis_tmp"; then \
		rm -f "$$dis_tmp"; echo "ERROR: $(OBJDUMP) -d $(BUILD)/opengate_reset_bc0015.elf failed"; exit 1; \
	 fi; \
	 fp_hits=$$(awk '/^[[:space:]]*[0-9a-f]+:/ { sub(/^[[:space:]]*[0-9a-f]+:[[:space:]]+[0-9a-f]+[[:space:]]+/, ""); if ($$0 ~ /(^|[[:space:],{\[])([vq][0-9]+|[dsbh][0-9]+[,\]])|^(fmov|movi|ld1|st1|dup|fmla|fadd|fsub|fmul|fdiv)[[:space:]]/) print }' "$$dis_tmp" | wc -l | tr -d ' '); \
	 rm -f "$$dis_tmp"; \
	 if [ "$$fp_hits" != "0" ]; then \
		echo "ERROR: $(BUILD)/opengate_reset_bc0015.elf contains $$fp_hits FP/ASIMD instructions"; exit 1; \
	 fi; \
	 echo "Built $(BUILD)/opengate_reset_bc0015.bin ($$sz B uncompressed <= 7200 B Cetus SPI budget, 0 FP/NEON insns, AArch64 entry 0xFE020000, toolchain=$(ACTIVE_TC))"

verify-regmatrix-probe: $(REGMAT_PROBE_ELFS) $(REGMAT_PROBE_BINS)
	@if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 for name in p5_46 p6_44 p7_43; do \
		elf="$(BUILD)/regmatrix_probe_$$name.elf"; \
		bin="$(BUILD)/regmatrix_probe_$$name.bin"; \
		sig=$$(od -An -tx1 -N4 "$$elf" | tr -d ' \n'); \
		mach=$$(od -An -tx1 -j18 -N2 "$$elf" | tr -d ' \n'); \
		entry=$$(od -An -tx1 -j24 -N8 "$$elf" | tr -d ' \n'); \
		sz=$$(wc -c < "$$bin" | tr -d ' '); \
		if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ]; then \
			echo "ERROR: Invalid AArch64 ELF header for $$elf (sig=$$sig mach=$$mach entry=$$entry)"; exit 1; \
		fi; \
		if [ "$$sz" -le 0 ] || [ "$$sz" -gt 7200 ]; then \
			echo "ERROR: $$bin ($$sz bytes) exceeds 7200 B Cetus 3.0s SPI timeout budget"; exit 1; \
		fi; \
		dis_tmp=$$(mktemp); \
		if ! $(OBJDUMP) -d "$$elf" > "$$dis_tmp"; then \
			rm -f "$$dis_tmp"; echo "ERROR: $(OBJDUMP) -d $$elf failed"; exit 1; \
		fi; \
		fp_hits=$$(awk '/^[[:space:]]*[0-9a-f]+:/ { sub(/^[[:space:]]*[0-9a-f]+:[[:space:]]+[0-9a-f]+[[:space:]]+/, ""); if ($$0 ~ /(^|[[:space:],{\[])([vq][0-9]+|[dsbh][0-9]+[,\]])|^(fmov|movi|ld1|st1|dup|fmla|fadd|fsub|fmul|fdiv)[[:space:]]/) print }' "$$dis_tmp" | wc -l | tr -d ' '); \
		rm -f "$$dis_tmp"; \
		if [ "$$fp_hits" != "0" ]; then \
			echo "ERROR: $$elf contains $$fp_hits FP/ASIMD instructions"; exit 1; \
		fi; \
		echo "Built $$bin ($$sz B uncompressed <= 7200 B Cetus SPI budget, 0 FP/NEON insns, AArch64 entry 0xFE020000, toolchain=$(ACTIVE_TC))"; \
	 done

verify-winwv-probe: $(WINWV_PROBE_ELFS) $(WINWV_PROBE_BINS)
	@if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 for name in p1_center p2a_top_zaf p2b_top_nozaf p3a_bot_zaf p3b_bot_nozaf; do \
		elf="$(BUILD)/winwv_probe_$$name.elf"; \
		bin="$(BUILD)/winwv_probe_$$name.bin"; \
		sig=$$(od -An -tx1 -N4 "$$elf" | tr -d ' \n'); \
		mach=$$(od -An -tx1 -j18 -N2 "$$elf" | tr -d ' \n'); \
		entry=$$(od -An -tx1 -j24 -N8 "$$elf" | tr -d ' \n'); \
		sz=$$(wc -c < "$$bin" | tr -d ' '); \
		if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ]; then \
			echo "ERROR: Invalid AArch64 ELF header for $$elf (sig=$$sig mach=$$mach entry=$$entry)"; exit 1; \
		fi; \
		if [ "$$sz" -le 0 ] || [ "$$sz" -gt 7200 ]; then \
			echo "ERROR: $$bin ($$sz bytes) exceeds 7200 B Cetus 3.0s SPI timeout budget"; exit 1; \
		fi; \
		dis_tmp=$$(mktemp); \
		if ! $(OBJDUMP) -d "$$elf" > "$$dis_tmp"; then \
			rm -f "$$dis_tmp"; echo "ERROR: $(OBJDUMP) -d $$elf failed"; exit 1; \
		fi; \
		fp_hits=$$(awk '/^[[:space:]]*[0-9a-f]+:/ { sub(/^[[:space:]]*[0-9a-f]+:[[:space:]]+[0-9a-f]+[[:space:]]+/, ""); if ($$0 ~ /(^|[[:space:],{\[])([vq][0-9]+|[dsbh][0-9]+[,\]])|^(fmov|movi|ld1|st1|dup|fmla|fadd|fsub|fmul|fdiv)[[:space:]]/) print }' "$$dis_tmp" | wc -l | tr -d ' '); \
		rm -f "$$dis_tmp"; \
		if [ "$$fp_hits" != "0" ]; then \
			echo "ERROR: $$elf contains $$fp_hits FP/ASIMD instructions"; exit 1; \
		fi; \
		echo "Built $$bin ($$sz B uncompressed <= 7200 B Cetus SPI budget, 0 FP/NEON insns, AArch64 entry 0xFE020000, toolchain=$(ACTIVE_TC))"; \
	 done

verify-planb-p2-probe: $(PLANB_P2_ELFS) $(PLANB_P2_BINS)
	@if [ -z "$(OBJDUMP)" ]; then \
		echo "ERROR: No objdump found to verify zero FP/ASIMD instructions"; exit 1; \
	 fi; \
	 for name in planb_p2_pdaf planb_p2_h2800 planb_p2_h3168 planb_p2b_h2800 planb_p2b_h3168 planb_p2b_h3168_r19_2d planb_p2c_h3168; do \
		elf="$(BUILD)/$$name.elf"; \
		bin="$(BUILD)/$$name.bin"; \
		sig=$$(od -An -tx1 -N4 "$$elf" | tr -d ' \n'); \
		mach=$$(od -An -tx1 -j18 -N2 "$$elf" | tr -d ' \n'); \
		entry=$$(od -An -tx1 -j24 -N8 "$$elf" | tr -d ' \n'); \
		sz=$$(wc -c < "$$bin" | tr -d ' '); \
		if [ "$$sig" != "7f454c46" ] || [ "$$mach" != "b700" ] || [ "$$entry" != "000002fe00000000" ]; then \
			echo "ERROR: Invalid AArch64 ELF header for $$elf (sig=$$sig mach=$$mach entry=$$entry)"; exit 1; \
		fi; \
		if [ "$$sz" -le 0 ] || [ "$$sz" -gt 7200 ]; then \
			echo "ERROR: $$bin ($$sz bytes) exceeds 7200 B Cetus 3.0s SPI timeout budget"; exit 1; \
		fi; \
		dis_tmp=$$(mktemp); \
		if ! $(OBJDUMP) -d "$$elf" > "$$dis_tmp"; then \
			rm -f "$$dis_tmp"; echo "ERROR: $(OBJDUMP) -d $$elf failed"; exit 1; \
		fi; \
		fp_hits=$$(awk '/^[[:space:]]*[0-9a-f]+:/ { sub(/^[[:space:]]*[0-9a-f]+:[[:space:]]+[0-9a-f]+[[:space:]]+/, ""); if ($$0 ~ /(^|[[:space:],{\[])([vq][0-9]+|[dsbh][0-9]+[,\]])|^(fmov|movi|ld1|st1|dup|fmla|fadd|fsub|fmul|fdiv)[[:space:]]/) print }' "$$dis_tmp" | wc -l | tr -d ' '); \
		rm -f "$$dis_tmp"; \
		if [ "$$fp_hits" != "0" ]; then \
			echo "ERROR: $$elf contains $$fp_hits FP/ASIMD instructions"; exit 1; \
		fi; \
		echo "Built $$bin ($$sz B uncompressed <= 7200 B Cetus SPI budget, 0 FP/NEON insns, AArch64 entry 0xFE020000, toolchain=$(ACTIVE_TC))"; \
	 done

clean:
	rm -rf $(BUILD)
