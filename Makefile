# Milk-V Duo (CV1800B / Duo 256M) — Sony A7R V Bridge & Offline Backup Suite
# Top-level build, host verification, and RISC-V cross-compilation Makefile.

CROSS_COMPILE ?= riscv64-unknown-linux-musl-
HOST_CC       ?= clang
STATIC        ?= 1
USB_PORT      ?= auto
TYPEC_CC      ?= auto

.PHONY: all help check test-uart test-fastboot test-system test-payload \
        build-duo build-duo-libusb build-fastboot build-chainload build-opengate \
        build-rtos clean

help:
	@echo "Milk-V Duo Sony A7R V Bridge — Targets:"
	@echo "  make check             Run ALL offline host verifications (UART C, Fastboot C/Python, system scripts, camera-payload builds)"
	@echo "  make build-duo         Cross-compile static RISC-V binaries for Milk-V Duo (zero-dep usbdevfs + uart_boot)"
	@echo "  make build-fastboot    Cross-compile AArch64 bare-metal camera-payload/build/fastboot.bin (default: typec; USB_PORT=typec|multi, TYPEC_CC=auto|cc1|cc2)"
	@echo "  make build-chainload   Cross-compile AArch64 pure-RAM chainload payload (camera-payload/build/chainload.bin)"
	@echo "  make build-opengate    Cross-compile AArch64 pure-RAM Open Gate payload (camera-payload/build/opengate_mvp1.bin)"
	@echo "  make build-duo-libusb  Cross-compile RISC-V binaries using libusb-1.0 backend"
	@echo "  make build-rtos        Cross-compile C906 small-core FreeRTOS/bare-metal serialboot object (requires RISC-V bare-metal toolchain)"
	@echo "  make clean             Clean build artifacts across all subdirectories"

all: check

check: test-uart test-fastboot test-system test-payload
	@echo ""
	@echo "============================================================"
	@echo " ALL MILK-V DUO PROJECT CHECKS PASSED"
	@echo "============================================================"

test-uart:
	@echo "=== [1/4] Building & testing uart-boot (host + C906 syntax check) ==="
	$(MAKE) -C uart-boot/linux CC=$(HOST_CC) test
	$(MAKE) -C uart-boot/rtos-c906 CC=$(HOST_CC) host-check

test-fastboot:
	@echo "=== [2/4] Building & testing usb-fastboot (C unit tests + Python selfcheck) ==="
	$(MAKE) -C usb-fastboot/c HOST_CC=$(HOST_CC) test
	python3 usb-fastboot/python/r5_duo_workflow.py selfcheck

test-system:
	@echo "=== [3/4] Verifying Milk-V Duo system & autostart POSIX scripts ==="
	sh system/deploy/verify-system-scripts.sh

test-payload:
	@echo "=== [4/4] Building & verifying AArch64 camera-payload (fastboot, chainload, opengate) ==="
	$(MAKE) -C camera-payload all chainload opengate USB_PORT=$(USB_PORT) TYPEC_CC=$(TYPEC_CC)

build-duo:
	@echo "=== Cross-compiling for Milk-V Duo ($(CROSS_COMPILE)gcc, STATIC=$(STATIC)) ==="
	$(MAKE) -C uart-boot/linux clean all CROSS_COMPILE=$(CROSS_COMPILE) STATIC=$(STATIC)
	$(MAKE) -C usb-fastboot/c clean linux CROSS_COMPILE=$(CROSS_COMPILE) STATIC=$(STATIC)

build-fastboot:
	@echo "=== Cross-compiling AArch64 camera-payload (USB_PORT=$(USB_PORT), TYPEC_CC=$(TYPEC_CC)) ==="
	$(MAKE) -C camera-payload clean all USB_PORT=$(USB_PORT) TYPEC_CC=$(TYPEC_CC)

build-chainload:
	@echo "=== Cross-compiling AArch64 pure-RAM chainload payload ==="
	$(MAKE) -C camera-payload chainload

build-opengate:
	@echo "=== Cross-compiling AArch64 pure-RAM Open Gate payload ==="
	$(MAKE) -C camera-payload opengate

build-duo-libusb:
	@echo "=== Cross-compiling for Milk-V Duo ($(CROSS_COMPILE)gcc, libusb) ==="
	$(MAKE) -C uart-boot/linux clean all CROSS_COMPILE=$(CROSS_COMPILE) STATIC=$(STATIC)
	$(MAKE) -C usb-fastboot/c clean linux-libusb CROSS_COMPILE=$(CROSS_COMPILE)

build-rtos:
	$(MAKE) -C uart-boot/rtos-c906 clean all

clean:
	$(MAKE) -C uart-boot/linux clean
	$(MAKE) -C uart-boot/rtos-c906 clean
	$(MAKE) -C usb-fastboot/c clean
	$(MAKE) -C camera-payload clean
