# Makefile for Milk-V Duo Sony A7R V Fastboot USB tools
#
# Targets:
#   make test          Build and run host unit tests (macOS or Linux, mock USB transport)
#   make linux         Build r5_fastboot_cli with zero-dependency Linux usbdevfs backend
#   make linux-libusb  Build r5_fastboot_cli with optional libusb-1.0 backend
#   make clean         Remove built binaries and object files
#
# Cross-compilation for Milk-V Duo (CV1800B / Duo 256M, RISC-V musl Linux):
#   CROSS_COMPILE=riscv64-unknown-linux-musl- STATIC=1 make linux

CROSS_COMPILE ?=
CC            := $(CROSS_COMPILE)gcc
PKG_CONFIG    ?= $(CROSS_COMPILE)pkg-config
HOST_CC       ?= cc

CFLAGS        := -std=c11 -O2 -Wall -Wextra -Werror
LDFLAGS       ?=
STATIC        ?= 0

ifeq ($(STATIC),1)
LDFLAGS       += -static
endif

CORE_SRCS     := sha256.c sha512.c fastboot_proto.c
CLI_SRC       := r5_fastboot_cli.c
TEST_SRC      := ../tests/test_fastboot_proto.c

BIN           := r5_fastboot_cli
TEST_BIN      := test_fastboot_proto

.PHONY: all test linux linux-libusb clean

all: test

test: $(TEST_BIN)
	./$(TEST_BIN)

$(TEST_BIN): $(CORE_SRCS) $(TEST_SRC) sha256.h sha512.h fastboot_proto.h usb_transport.h
	$(HOST_CC) $(CFLAGS) -I. -o $@ $(CORE_SRCS) $(TEST_SRC)

linux: $(CORE_SRCS) $(CLI_SRC) usb_usbfs.c sha256.h sha512.h fastboot_proto.h usb_transport.h
	$(CC) $(CFLAGS) -I. -o $(BIN) $(CORE_SRCS) $(CLI_SRC) usb_usbfs.c $(LDFLAGS)

# Note: libusb-1.0 is LGPL-2.1-or-later; link dynamically here to preserve
# LGPL relinking compliance. For static musl distribution use `make linux`.
linux-libusb: $(CORE_SRCS) $(CLI_SRC) usb_libusb.c sha256.h sha512.h fastboot_proto.h usb_transport.h
	$(CC) $(CFLAGS) -I. -o $(BIN) $(CORE_SRCS) $(CLI_SRC) usb_libusb.c $(LDFLAGS) \
		$$($(PKG_CONFIG) --cflags libusb-1.0 2>/dev/null || true) \
		$$($(PKG_CONFIG) --libs libusb-1.0 2>/dev/null || echo -lusb-1.0)

clean:
	rm -f $(BIN) $(TEST_BIN) *.o
