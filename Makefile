# Milk-V Duo (CV1800B / Duo 256M) — Sony A7R V Bridge & Offline Backup Suite
# Top-level build, host verification, and RISC-V cross-compilation Makefile.

CROSS_COMPILE ?= riscv64-unknown-linux-musl-
HOST_CC       ?= clang
STATIC        ?= 1

.PHONY: all help check test-uart test-fastboot test-system \
        build-duo build-duo-libusb build-rtos clean

help:
	@echo "Milk-V Duo Sony A7R V Bridge — Targets:"
	@echo "  make check             Run ALL offline host verifications (UART C tests, Fastboot C/Python tests, system POSIX scripts)"
	@echo "  make build-duo         Cross-compile static RISC-V binaries for Milk-V Duo (zero-dep usbdevfs + uart_boot)"
	@echo "  make build-duo-libusb  Cross-compile RISC-V binaries using libusb-1.0 backend"
	@echo "  make build-rtos        Cross-compile C906 small-core FreeRTOS/bare-metal serialboot object (requires RISC-V bare-metal toolchain)"
	@echo "  make clean             Clean build artifacts across all subdirectories"

all: check

check: test-uart test-fastboot test-system
	@echo ""
	@echo "============================================================"
	@echo " ALL MILK-V DUO PROJECT CHECKS PASSED"
	@echo "============================================================"

test-uart:
	@echo "=== [1/3] Building & testing uart-boot (host + C906 syntax check) ==="
	$(MAKE) -C uart-boot/linux CC=$(HOST_CC) clean test
	$(MAKE) -C uart-boot/rtos-c906 CC=$(HOST_CC) host-check

test-fastboot:
	@echo "=== [2/3] Building & testing usb-fastboot (C unit tests + Python selfcheck) ==="
	$(MAKE) -C usb-fastboot/c CC=$(HOST_CC) clean test
	python3 usb-fastboot/python/r5_duo_workflow.py selfcheck

test-system:
	@echo "=== [3/3] Verifying Milk-V Duo system & autostart POSIX scripts ==="
	sh system/deploy/verify-system-scripts.sh

build-duo:
	@echo "=== Cross-compiling for Milk-V Duo ($(CROSS_COMPILE)gcc, STATIC=$(STATIC)) ==="
	$(MAKE) -C uart-boot/linux clean all CROSS_COMPILE=$(CROSS_COMPILE) STATIC=$(STATIC)
	$(MAKE) -C usb-fastboot/c clean linux CROSS_COMPILE=$(CROSS_COMPILE) STATIC=$(STATIC)

build-duo-libusb:
	$(MAKE) -C uart-boot/linux clean all CROSS_COMPILE=$(CROSS_COMPILE) STATIC=$(STATIC)
	$(MAKE) -C usb-fastboot/c clean linux-libusb CROSS_COMPILE=$(CROSS_COMPILE)

build-rtos:
	$(MAKE) -C uart-boot/rtos-c906 clean all

clean:
	$(MAKE) -C uart-boot/linux clean
	$(MAKE) -C uart-boot/rtos-c906 clean
	$(MAKE) -C usb-fastboot/c clean
