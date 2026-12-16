# Makefile for Milk-V Duo C906 @ 700 MHz FreeRTOS / bare-metal serialboot module
#
# Target build inside Milk-V Duo SDK (RISC-V C906 toolchain):
#   make CROSS_COMPILE=riscv64-unknown-elf-
#
# Optional FreeRTOS SDK integration:
#   make CROSS_COMPILE=riscv64-unknown-elf- FREERTOS_INC=/path/to/freertos/include \
#        EXTRA_CFLAGS="-DFREERTOS_BUILD"
#
# Host compile-check (object file only, verifies syntax & -Werror cleanliness):
#   make host-check

CROSS_COMPILE ?= riscv64-unknown-elf-
CC            := $(CROSS_COMPILE)gcc
AR            := $(CROSS_COMPILE)ar

# T-Head C906 (RV64GC / XThead) bare-metal / FreeRTOS flags
RISCV_FLAGS   := -march=rv64imafdc -mabi=lp64d -mcmodel=medany -ffreestanding -fno-builtin
CFLAGS        := -std=c11 -O2 -Wall -Wextra -Werror -I.. $(EXTRA_CFLAGS)

ifdef FREERTOS_INC
CFLAGS        += -I$(FREERTOS_INC)
endif

OBJ           := c906_serialboot.o
LIB           := libc906_serialboot.a

.PHONY: all host-check clean

all: $(LIB)

$(OBJ): c906_serialboot.c c906_serialboot.h ../protocol.h
	$(CC) $(RISCV_FLAGS) $(CFLAGS) -c -o $@ $<

$(LIB): $(OBJ)
	$(AR) rcs $@ $<

host-check: c906_serialboot.c c906_serialboot.h ../protocol.h
	cc -std=c11 -O2 -Wall -Wextra -Werror -I.. -c -o c906_serialboot_hostcheck.o c906_serialboot.c
	rm -f c906_serialboot_hostcheck.o

clean:
	rm -f $(OBJ) $(LIB) c906_serialboot_hostcheck.o
