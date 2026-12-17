# Third-Party Notices and Attributions

This repository uses clean per-directory licensing:
- Root Milk-V Duo host software (`uart-boot/`, `usb-fastboot/`, `system/`):
  **MIT License** (see `LICENSE`).
- Standalone camera-side bare-metal AArch64 RAM payload (`camera-payload/`):
  **GPL-2.0-only** (see `camera-payload/LICENSE`), running independently on the
  camera processor and communicating with Milk-V Duo strictly over UART and USB
  Fastboot protocols.

This repository does **not** bundle, distribute, or relicense any Sony firmware,
BootROM dumps, hardcoded Sony encryption keys, or Milk-V Duo vendor SDK binaries.
In `camera-payload/src/crypto_spacc.c`, the eMMC AES-256-XTS key is derived
dynamically at runtime on the camera itself from the camera's mapped BootROM and
eMMC `boot0` loader rather than stored in source code.

---

## 1. sony-a7r5-custom-firmware (`tools/r5-slots`)

- Upstream: https://github.com/Hearts-Ace/sony-a7r5-custom-firmware

Portions of `usb-fastboot/python/r5_duo_workflow.py` (BK4 container parsing,
FAT12 reader, logical slot inspection, and Darwin watchdog checks) and
`usb-fastboot/c/fastboot_proto.c` / `usb-fastboot/c/r5_fastboot_cli.c`
(Fastboot command allowlist and staged transfer state machine) are derived from
`Hearts-Ace/sony-a7r5-custom-firmware`.

```text
The MIT License (MIT)

Copyright (c) 2026 Hearts-Ace and R5 firmware research contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 2. ILCE-7M4-RE (`scripts/push_payload.py` & `"uart_boot 1"` wire format)

- Upstream: https://github.com/DavidBuchanan314/ILCE-7M4-RE

The `"uart_boot 1"` 3-byte framed wire protocol (`CMD_PING`..`CMD_UART`,
`EVT_ACK`..`EVT_UART`) and serial-boot record framing specification in
`uart-boot/` follow the open protocol documented by
`DavidBuchanan314/ILCE-7M4-RE`.

```text
MIT License

Copyright (c) 2026 David Buchanan

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 3. Sony-PMCA-RE (BK4 Backup Container Reference)

- Upstream: https://github.com/ma1co/Sony-PMCA-RE

The BK4 backup container structure parsed in
`usb-fastboot/python/r5_duo_workflow.py` references the format documented by
`ma1co/Sony-PMCA-RE` (`pmca/backup/__init__.py`, MIT License).

---

## 4. Runtime / Build Ecosystem Boundaries

- **Camera-Side Bare-Metal Payload (`camera-payload/`, GPL-2.0-only)**:
  Implements clean-room CXD90057/CXD90058 hardware bring-up following public
  Linux kernel device-tree and driver register interfaces (`cxd90057.dtsi`,
  `usb_ss.dtsi`, `usb_otgcore`, `dwc3-of-cxd`, `cxd-phy`, `elpspacc`,
  `arasan sdhci`, `sdm2_partition_table.h`, `pm_core.c`) and the Android
  Fastboot USB protocol.
  Compiles into an independent AArch64 binary (`camera-payload/build/fastboot.bin`)
  with zero hardcoded Sony keys or firmware.
- **Linux UAPI Headers** (`<asm/ioctls.h>`, `<asm/termbits.h>`,
  `<linux/usb/ch9.h>`, `<linux/usbdevice_fs.h>`): Included only via standard
  kernel UAPI interfaces covered by the `Linux-syscall-note` exception.
- **Milk-V Duo `/dev/cvi-rtos-cmdqu` Mailbox ABI**: `uart-boot/protocol.h`
  declares only a clean-room minimal 8-byte binary ABI descriptor for user-space
  `ioctl` interoperability and does not copy vendor kernel driver headers.
  If you integrate `uart-boot/rtos-c906/` into a Milk-V Duo SDK FreeRTOS image,
  the resulting firmware binary is subject to your Milk-V Duo SDK and FreeRTOS
  (MIT) license terms.
- **musl libc** (MIT License): Default static C library for `make build-duo`
  zero-dependency `usbdevfs` builds (`r5_fastboot_cli` and `duo_uart_boot`).
- **libusb-1.0** (LGPL-2.1-or-later): Optional backend (`make build-duo-libusb`
  / `linux-libusb`). Dynamic linking is used by default for `linux-libusb`;
  precompiled static distribution should use the zero-dependency `usbdevfs`
  (`linux`) target instead.
