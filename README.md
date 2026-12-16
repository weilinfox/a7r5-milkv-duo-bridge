# Milk-V Duo — Sony A7R V 脱机引导与备份套件（`milkv-duo-r5-bridge`）

本独立项目专为 **Milk-V Duo（CV1800B / Duo 256M）** 设计，利用板载 **40-pin 排针 + 板载 Type-C（USB Host）+ 板载 MicroSD 卡槽 + 蓝色状态 LED + 双核异构 RISC-V（Linux 大核 + C906 实时小核）**，实现针对 **Sony A7R V（ILCE-7RM5）** 的 BootROM 底层串口 RAM 注入与高速 USB Fastboot 脱机只读备份、校验及开机自启动。

> **安全原则**
> 1. **电气红线**：Sony Multi 15 针串口为 **1.8V 开漏逻辑域**，Milk-V Duo 排针为 **3.3V**，**严禁直连**！必须经过 **1.8V 隔离 / 电平转换电路**（默认由 `GP8 / GPIO 373` 控制使能，空闲时自动保持高阻隔离）。
> 2. **默认只读**：开机自启动默认运行 **`readonly` 只读备份模式**，绝不会在开机时自动向相机 eMMC 发送任何 `flash:` 写入命令。
> 3. **载荷自备**：本仓库不包含原厂固件、BootROM 或相机侧 `fastboot.bin`（用户需自行放入 `/mnt/sd/r5-duo/fastboot.bin` 或 FAT32 `/boot/r5-duo/fastboot.bin`；支持在 `r5-duo.conf` 中可选配置 `PAYLOAD_SHA256` 校验和与 32 位 BootROM 解锁码 `UNLOCK_CODE`，且自动兼容 Windows CRLF 换行）。

---

## 目录结构

```text
milkv-duo-r5-bridge/
├── Makefile                        # 一键全模块主机自检（make check）与 RISC-V 交叉编译（make build-duo）
├── README.md                       # 本总览文档
├── uart-boot/                      # BootROM 48000 baud 串口 RAM 注入软件
│   ├── README.md                   # 协议、Linux termios2 后端与 C906 小核后端说明
│   ├── protocol.h                  # uart_boot 1 帧协议 + BootROM 记录打包 + CV1800B Mailbox 定义
│   ├── linux/                      # Milk-V Duo Linux 侧 C 源码（duo_uart_boot）
│   ├── rtos-c906/                  # Milk-V Duo C906 实时小核（700 MHz）精确时序模块
│   └── tests/test_uart_protocol.c  # 主机单元测试（4,338 项断言）
├── usb-fastboot/                   # Linux USB Fastboot 主机工具与脱机工作流
│   ├── README.md                   # 零依赖 usbdevfs / libusb-1.0 与安全模式说明
│   ├── c/                          # r5_fastboot_cli（零外部依赖 usbdevfs + statvfs 空间保护 + 内置 SHA-256/SHA-512 冷重读双哈希）
│   ├── python/                     # r5_duo_workflow.py（可选 Python 工作流，默认使用纯 C 后端）
│   └── tests/test_fastboot_proto.c # Fastboot 协议、空间保护、双哈希与看门狗主机单元测试
└── system/                         # Milk-V Duo Buildroot 系统配置、USB Host 与开机自启动
    ├── README.md                   # 系统部署、LED 状态码、TF 卡目录布局与排障手册
    ├── bin/                        # duo-pinmux-setup.sh / duo-usb-host.sh / duo-led.sh / duo-expand-rootfs.sh / r5-duo-runner.sh
    ├── init/                       # r5-duo.conf / auto.sh (/mnt/system/auto.sh) / S99z-r5-duo-bridge
    └── deploy/                     # install-to-duo.sh（单次 SSH 部署）与 verify-system-scripts.sh
```

---

## 整体硬件与软件架构

```text
                    +-------------------------------------------+
                    |           External Regulated 5V           |
                    +---------------------+---------------------+
                                          | (feeds both VSYS Pin39 & VBUS Pin40)
                                          v
+-------------------------------------------------------------------------------+
|                     Milk-V Duo (CV1800B / Duo 256M)                           |
|                                                                               |
|  [MicroSD Slot]       /mnt/sd/r5-duo/fastboot.bin & backups/ & r5-duo.conf   |
|  [Blue LED Auto: 440/354] 慢闪待机 / 快闪备份 / 常亮成功 / 2闪Debug / 3-5闪错误码 |
|  [GP12/GP13 UART0]    保留为 Milk-V Duo Linux 调试串口（不接相机）              |
|                                                                               |
|  +---------------------------+      +--------------------------------------+  |
|  | GP4 (Pin6) UART2/4_TX     |      | USB Host Mode                        |  |
|  | GP5 (Pin7) UART2/4_RX     |      |  r5_fastboot_cli (Linux usbdevfs)    |  |
|  | GP6 (Pin9) RESET (GPIO375)|      |  (default pure-C backend)            |  |
|  | GP7 (Pin10) Mode (GPIO374)|      +------------------+-------------------+  |
|  | GP8 (Pin11) OE   (GPIO373)|                         |                      |
|  +-------------+-------------+                         |                      |
+----------------|---------------------------------------|----------------------+
                 | 3.3V Logic                            | USB-C OTG + A-to-C
                 v                                       | (Fastboot 18d1:4ee0)
    +-------------------------+                          |
    | 1.8V Open-Drain / Level |  (Plan A: BAT54S+MOSFET  |
    |   Isolation Circuit     |   or Plan B: TXS0104E)   |
    +------------+------------+                          |
                 | 1.8V Open-Drain (RX/TX/RESET/GND)     |
                 v                                       v
+-------------------------------------------------------------------------------+
|                         Sony A7R V (ILCE-7RM5)                                |
|  [MULTI 15-Pin Port] BootROM 48000 baud RAM Entry    [USB-C Port] Fastboot    |
+-------------------------------------------------------------------------------+
```

---

## 快速上手

### 1. 本机运行全套离线验证（不连接相机）
```sh
make check
```
该命令依次完成：
1. 编译并运行 `uart-boot` 主机单元测试（4,338 项断言）+ `duo_uart_boot selfcheck` + `rtos-c906` 严格编译检查；
2. 编译并运行 `usb-fastboot` 主机单元测试（SHA-256/SHA-512、空间保护、`.part` 原子落盘双哈希校验、白名单、模拟 USB 状态机、看门狗解析）+ `r5_duo_workflow.py selfcheck`；
3. 对 `system/` 下所有 BusyBox POSIX 脚本执行 `sh -n` 语法检查与 60 项 `--dry-run`、CRLF 配置解析及安全负向测试。

### 2. 为 Milk-V Duo 交叉编译静态 RISC-V 二进制
- **Linux（Milk-V 官方工具链）**：
  ```sh
  make build-duo CROSS_COMPILE=riscv64-unknown-linux-musl- STATIC=1
  ```
- **macOS / Linux（使用 `zig cc`）**：
  ```sh
  make -C uart-boot/linux clean all CC="zig cc -target riscv64-linux-musl" LDFLAGS="-pthread -static -s"
  make -C usb-fastboot/c clean linux CC="zig cc -target riscv64-linux-musl" LDFLAGS="-static -s"
  ```
编译产物零外部动态库依赖（直接使用 Linux 内核 `usbdevfs` 与内置 SHA-256）：
- `uart-boot/linux/duo_uart_boot`
- `usb-fastboot/c/r5_fastboot_cli`

### 3. 一键部署到 Milk-V Duo
通过默认 USB-NCM / RNDIS SSH（`192.168.42.1`）或直接写入挂载的 TF 卡目录：
```sh
# 方式 A：通过单次 SSH 部署到运行中的 Milk-V Duo
sh system/deploy/install-to-duo.sh --host root@192.168.42.1 --require-binaries

# 方式 B：离线写入本地挂载的 Milk-V Duo rootfs / boot 分区
sh system/deploy/install-to-duo.sh --rootfs-dir /path/to/rootfs --boot-dir /path/to/boot --require-binaries
```
随后将自备的 `fastboot.bin` 放入 Milk-V Duo TF 卡的 `/mnt/sd/r5-duo/fastboot.bin`（或 FAT32 `/boot/r5-duo/fastboot.bin`）。如需启用 32 位 BootROM 解锁码或外接带 10 kΩ 上拉的 `GP7/SW1` 模式按键，可在 `/boot/r5-duo/r5-duo.conf` 中设置 `UNLOCK_CODE="0x..."` 或 `ENABLE_MODE_BUTTON="1"`（裸板默认 `ENABLE_MODE_BUTTON="0"`，避免 `GP7` 内部下拉误入桥接模式）。完成硬件安全检查后再连接相机上电。

---

## 脱机使用流程与状态机（零 SSH / 零串口）

1. **开机隔离与自动扩容**：上电瞬间 `GP8 (MULTI_EN) = 0`（1.8V 转换器高阻隔离）、`GP6 (RESET)` 输入高阻；随后自动运行 `duo-expand-rootfs.sh --auto`，新烧录的大容量 SD 卡首次开机自动在线扩满 `/dev/mmcblk0p2`（已扩过则毫秒级跳过，全程无需 SSH）。
2. **本地自检（不碰相机）**：检查 `fastboot.bin`（缺文件立即 **3 闪**）、运行时二进制/串口设备（异常立即 **5 闪**）与可用空间（自动扩容后仍不足 `64 MiB` 立即 **4 闪**，绝不自动删旧备份），随后切换 USB1 到 Host 模式。
3. **插线顺序无关**：
   - **先插相机再通电**：首次探测即捕获相机进入备份；
   - **先通电再插相机**：未插相机时**不报错**，保持 `GP8=0` 隔离与 **1 Hz 慢闪待机**，每 4 秒温和探测一次，随时插上 Multi + USB-C 即可自动触发。
4. **双哈希冷重读校验与安全收尾**：检测到 `18d1:4ee0` 后切到 **5 Hz 快闪** → 检查看门狗并解析 `oem partition` 精确容量复检空间（不足则先安全重启相机再 **4 闪**）→ 以 `.part` 临时文件写入并同步流式计算 **SHA-256 + SHA-512** → `fsync` + 清页缓存后从 SD 卡冷重读复算双哈希 → 逐字节一致且收到 `OKAY` 才原子提交并生成 `SHA256SUMS.txt` / `SHA512SUMS.txt` / `LAST_STATUS.txt` → 自动重启相机、`GP8=0` 隔离、蓝灯**常亮**并停止探测。

---

## LED 状态灯一览（板载蓝色 LED，`LED_GPIO="auto"`：Duo 64M 为 `440`，Duo 256M 为 `354`）

| 闪烁模式 | 含义 |
|---|---|
| **慢闪（1 Hz）** | 待机就绪：等待插入相机 Multi + USB-C（`GP8=0` 隔离态，随时可插线） |
| **快闪（5 Hz）** | 已识别相机，正在备份并执行传输/冷重读双哈希校验（请勿拔线） |
| **常亮** | 只读备份与 SHA-256 + SHA-512 双哈希冷重读校验全部通过，相机已安全重启，可断电拔线 |
| **2 闪 + 停顿** | Debug / 桥接模式（开机时 `SW1` 按下，USB 保持 RNDIS SSH） |
| **3 闪 + 停顿** | 缺少 `fastboot.bin`（`err-payload`） |
| **4 闪 + 停顿** | SD 卡空间不足（自动扩容后仍不够，绝不自动删旧备份，`err-space`） |
| **5 闪 + 停顿** | 相机传输失败或 SD 卡冷重读双哈希校验不匹配（`err-io`） |

---

## 免责声明（Disclaimer）

本项目仅提供面向 **Milk-V Duo** 的开源串口与 USB Fastboot 通信、只读备份及校验工具。连接相机 1.8V Multi 接口或操作相机存储存在硬件损坏与保修失效风险，使用前请务必确认外部 1.8V 电平隔离电路与引脚连线，任何操作风险均由使用者自行承担。

## 致谢与上游参考（Credits & Upstream）

- [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)：Sony CXD90057 BootROM 串口引导协议与 `"uart_boot 1"` 帧规范（MIT）
- [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware)：A7R V Fastboot 命令白名单、看门狗检查与 `r5-slots` 工作流参考（MIT）
- [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)：Sony BK4 备份容器格式参考（MIT）

## 许可证（License）

- 本仓库原创源码与脚本依据根目录 [LICENSE](LICENSE) 采用 **MIT License** 开源。
- 上述派生与协议参考模块的原始版权声明及许可全文保留于 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- 本仓库不包含也不重新授权任何相机厂商固件、BootROM 转储、RAM 载荷（`fastboot.bin`）或加密密钥。
