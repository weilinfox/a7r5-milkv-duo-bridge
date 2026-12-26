# Milk-V Duo — Sony A7R V 纯内存 Open Gate 注入、引导与脱机备份套件（`milkv-duo-r5-bridge`）

本独立项目专为 **Milk-V Duo（CV1800B / Duo 256M）** 设计，利用板载 **40-pin 排针 + USB Host（底板 `USB1` 默认接相机侧面 USB Type-C，也支持编译切回 Multi 前排 USB 2.0）+ 板载 MicroSD 卡槽 + 蓝色状态 LED + 双核异构 RISC-V（Linux 大核 + C906 实时小核）**，围绕 **Sony A7R V（`ILCE-7RM5`，FW 4.00）** 提供一套完整的 **Route A 纯内存 BootROM 串口注入与底层研究平台**：

- **纯内存 3:2 Open Gate 视频注入（零闪存写入）**：通过 `opengate_mvp1.bin`（AArch64 BCJ + LZMA1 SFX，`7188 B <= 7200 B`）在相机冷启阶段纯内存注入 Mira/Cetus 双芯片，实现全画幅 4K/8K 统一 3:2 Open Gate 录制、满屏 3:2 取景回放与纯 RAM 静/动态坏点屏蔽修复，支持 Milk-V Duo 脱机开机自动注入（`R5_MODE="opengate"`），**断电重启即 100% 恢复原厂固件**；
- **IMX451 传感器纯 RAM 探测与研究框架**：提供独立隔离的 `chainload`、`regmatrix-probe`、`winwv-probe`（及应急 `reset-bc0015`）裸机载荷，在严格零写闪存与零触碰 Backup NVRAM 影子区的前提下验证传感器寄存器、垂直窗口平移与高分辨率读出方案（已实机定量证实 `0x45` 具备完整 3:2 垂直扫描范围 `[97, 6433)`，正向全幅 `4752×3168 → 3840×2560 @ 30p` 推进）；
- **480 Mbps 高速 USB Fastboot 脱机只读备份与双哈希校验**：出厂默认 `R5_MODE="readonly"`，自动脱机导出 Mira/Cetus BootROM、Cetus OSPI-NOR、eMMC 全盘及解密 `nflasha2`，并完成流式 + 清缓存冷重读 **SHA-256 + SHA-512** 双哈希校验。

> **配套开源硬件载板**：[sony-injector（立创开源硬件平台 OSHWHub）](https://oshwhub.com/weilinfox/project_ctyeqbpn)（集成 Milk-V Duo 40-pin 接口、1.8V 电平隔离/开关电路、`USB1` 相机接口、`USB2` CH343G 调试串口与 `SW1` 模式按键）。

> **安全与硬件连接硬性规则（实机验证）**
> 1. **电气红线**：Sony Multi 15 针串口为 **1.8V 开漏逻辑域**，Milk-V Duo 排针为 **3.3V**，**严禁直连**！必须经过 **1.8V 隔离 / 电平转换电路**（默认由 `GP8 / GPIO 373` 控制使能，空闲时自动保持高阻隔离）。
> 2. **底板 `USB1` 与 Duo 本体 Type-C 严禁同时插线（哪怕空线也不行）**：在载板 `sony-injector` 上，`USB1` 的 `D+/D-` 与 Milk-V Duo 本体 Type-C 并联；**哪怕空闲口只插了一根另一头悬空的线缆**，也会形成高速开路短截线破坏信号完整性：
>    - **Debug 模式（接电脑用 RNDIS / USB-NCM SSH `192.168.42.1`）**：必须**彻底拔空底板 `USB1`**（连悬空线都不能插），否则电脑端**不会出现 RNDIS / USB 网卡**；
>    - **相机工作模式（`USB1` 接相机）**：必须**彻底拔空 Duo 本体 Type-C**（连悬空线都不能插），否则相机 USB 枚举会报 `device descriptor read/64, error -71`。
> 3. **相机开机前必须先连好 `USB1` 与 Multi 线（默认走机身侧面 USB Type-C，也支持编译切回 Multi 前排 USB 2.0，均已实机验证）**：
>    - **默认编译（`USB_PORT=typec`，[camera-payload/include/r5_config.h](camera-payload/include/r5_config.h) 默认 `R5_USB_PORT_TYPEC 1`）**：通过 A7R V 实机验证的 `GPIO(17,16)` 切口开关与 `GPIO(13,1)` 正反插 CC1/CC2 自动翻转，让裸机 Fastboot（`18d1:4ee0`）直接走**机身侧面 USB Type-C 口**（480 Mbps High-Speed）。此时 Multi 只需接后排 4 根 1.8V 串口线，底板 `USB1` 用普通双头 Type-C 线直连相机侧面 Type-C 口即可（正反插均可）；
>    - **可选切回 Multi 前排 USB 2.0（`make build-fastboot USB_PORT=multi`，或在 [camera-payload/include/r5_config.h](camera-payload/include/r5_config.h) 中设 `R5_USB_PORT_TYPEC 0`）**：保持冷复位默认路由，让 Fastboot（`18d1:4ee0`）走相机 **Multi 15 针前排 USB 2.0 引脚（`A1=5V, A2=D-, A3=D+, A5=GND`）**；
>    - 无论哪种路由，都请先在相机**关机状态**下插好底板 `USB1` 与 `Multi` 串口线，再将相机电源打到 **ON**；不要等相机开机进入正常拍照模式后再插 `USB1`。
> 4. **Route A 零闪存写入与默认只读**：开机自启动出厂默认运行 **`readonly` 只读备份模式**，绝不会向相机 eMMC / OSPI-NOR 发送任何 `flash:` 写入命令；即使切至 **`opengate` 纯内存注入**或运行传感器纯 RAM 探针，亦严格禁止写入任何机内闪存及 Backup NVRAM 影子区（详见 [docs/INCIDENT_ROUTE_A_BC0015.md](docs/INCIDENT_ROUTE_A_BC0015.md)），断电重启即 100% 恢复原厂固件。
> 5. **零硬编码密钥与必填 `UNLOCK_CODE`**：
>    - `camera-payload/`（独立 `GPL-2.0-only` 目录，无硬编码索尼密钥、无原厂固件）可由本仓库直接编译产出 `fastboot.bin`，运行时在相机内存动态推导 eMMC 解密密钥，并随 `install-to-duo.sh` 一键部署到 Milk-V Duo；
>    - **重要**：出于合规原则，本仓库**绝不内置** CXD90057 BootROM 的 32 位解锁码（模板 [r5-duo.conf](system/init/r5-duo.conf) 中默认留空 `UNLOCK_CODE=""`），但 A7R V BootROM 在缺少合法 `SET_UNLOCK` 时不会跳转执行 `fastboot.bin`（不填无法启动）。请用户自行参考上游仓库 [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE) 获取对应机型的 32 位解锁码，并填写到本地 Duo SD 卡的 `/boot/r5-duo/r5-duo.conf`（或 `/mnt/sd/r5-duo/r5-duo.conf`）中 `UNLOCK_CODE="0x..."`（写一次即可，脱机开机自启会自动读取，无需每次在命令行传参；支持 Windows CRLF 换行）。

---

## 目录结构

```text
milkv-duo-r5-bridge/
├── Makefile                        # 一键全模块主机自检（make check）与 RISC-V 交叉编译（make build-duo）
├── README.md                       # 本总览文档
├── docs/                           # 专题评估与安全规范（含 INCIDENT_ROUTE_A_BC0015.md、PLAN_B_PROBE_FEASIBILITY.md）
├── uart-boot/                      # BootROM 48000 baud 串口 RAM 注入软件
│   ├── README.md                   # 协议、Linux termios2 后端与 C906 小核后端说明
│   ├── protocol.h                  # uart_boot 1 帧协议 + BootROM 记录打包 + CV1800B Mailbox 定义
│   ├── linux/                      # Milk-V Duo Linux 侧 C 源码（duo_uart_boot）
│   ├── rtos-c906/                  # Milk-V Duo C906 实时小核（700 MHz）精确时序模块
│   └── tests/test_uart_protocol.c  # 主机单元测试（4,338 项断言）
├── usb-fastboot/                   # Linux USB Fastboot 主机工具与脱机工作流（MIT）
│   ├── README.md                   # 零依赖 usbdevfs / libusb-1.0 与安全模式说明
│   ├── c/                          # r5_fastboot_cli（零外部依赖 usbdevfs + statvfs 空间保护 + 内置 SHA-256/SHA-512 冷重读双哈希）
│   ├── python/                     # r5_duo_workflow.py（可选 Python 工作流，默认使用纯 C 后端）
│   └── tests/test_fastboot_proto.c # Fastboot 协议、空间保护、双哈希与看门狗主机单元测试
├── camera-payload/                 # 相机侧 AArch64 裸机 RAM 载荷源码（独立 GPL-2.0-only，0 硬编码密钥）
│   ├── README.md                   # 相机载荷架构、侧面 Type-C / Multi 路由、Phase-2 Plan A/B Open Gate 与编译说明
│   ├── LICENSE                     # GPL-2.0-only 独立许可声明
│   ├── Makefile                    # 一键编译 fastboot.bin / chainload.bin / opengate_mvp1.bin（另有独立 regmatrix-probe / winwv-probe / reset-bc0015）
│   ├── include/                    # 编译配置 r5_config.h、FW 4.00 ABI r5_fw400_abi.h（含 Backup 影子区禁写红线）
│   ├── src/                        # CXD90057 (Mira) DWC3 USB、Arasan SDHCI、动态密钥 SPACC、Darwin SIO、Fastboot 服务端
│   ├── cetus/                      # CXD90058 (Cetus) 协处理器 SPI/UART 代理与可选链式引导代理
│   ├── chainload/                  # 路线 A 纯内存冷启链式引导（main.c）、纯 RAM 传感器探测（regmatrix_probe.c / winwv_probe.c）与独立恢复载荷（reset_bc0015.c）
│   └── opengate/                   # 路线 A 3:2 Open Gate：LZMA1 自解压壳（sfx_lzma.c <=7200 B）与 Linux libmpr.so 内存补丁器（og_patch.c）
└── system/                         # Milk-V Duo Buildroot 系统配置、USB Host 与开机自启动（MIT）
    ├── README.md                   # 系统部署、R5_MODE=readonly/opengate、LED 状态码与排障手册
    ├── bin/                        # duo-pinmux-setup.sh / duo-usb-host.sh / duo-led.sh / duo-expand-rootfs.sh / r5-duo-runner.sh / r5-duo-fulldump.sh
    ├── init/                       # r5-duo.conf / auto.sh (/mnt/system/auto.sh) / S99z-r5-duo-bridge
    └── deploy/                     # install-to-duo.sh（单次 SSH 部署）与 verify-system-scripts.sh（90 项校验）
```

---

## 整体硬件与软件架构

> 配套载板原理图与 PCB 工程：[sony-injector @ OSHWHub](https://oshwhub.com/weilinfox/project_ctyeqbpn)

```text
                    +-------------------------------------------+
                    |           External Regulated 5V           |
                    +---------------------+---------------------+
                                          | (feeds both VSYS Pin39 & VBUS Pin40)
                                          v
+-------------------------------------------------------------------------------+
|                     Milk-V Duo (CV1800B / Duo 256M)                           |
|                                                                               |
|  [MicroSD Slot]       /mnt/sd/r5-duo/{fastboot,opengate_mvp1}.bin & backups/  |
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
                 | 3.3V Logic                            | Carrier USB1 (Host)
                 v                                       | (Fastboot 18d1:4ee0)
    +-------------------------+                          |
    | 1.8V Open-Drain / Level |  (Plan A: BAT54S+MOSFET  |
    |   Isolation Circuit     |   or Plan B: TXS0104E)   |
    +------------+------------+                          |
                 | 1.8V Open-Drain (RX/TX/RESET/GND)     | USB 2.0 HS (Side Type-C; optional Multi A1/A2/A3/A5)
                 v                                       v
+-------------------------------------------------------------------------------+
|                         Sony A7R V (ILCE-7RM5)                                |
|  [MULTI 15-Pin Rear Row] BootROM 48000 baud UART  [Side USB-C] USB Fastboot   |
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
3. 对 `system/` 下所有 BusyBox POSIX 脚本执行 `sh -n` 语法检查与 **90 项** `--dry-run`、CRLF 配置解析、`R5_MODE="opengate"` 与安全负向测试；
4. 编译并校验相机侧全部 AArch64 裸机载荷：`camera-payload/build/fastboot.bin`（`<= 64 KiB`）、`chainload.bin`（`<= 64 KiB`）与 `opengate_mvp1.bin`（AArch64 BCJ + LZMA1 SFX **`7188 B <= 7200 B`**），均强制检查入口 `0xFE020000`、零 FP/NEON 指令、`sfx_lzma_host` 往返校验、内置标志与 USB 端口一致性。

### 2. 为 Milk-V Duo 与相机交叉编译全部产物
- **Linux（Milk-V 官方工具链 + `aarch64-linux-gnu-gcc`）**：
  ```sh
  make build-duo CROSS_COMPILE=riscv64-unknown-linux-musl- STATIC=1
  make build-fastboot
  ```
- **macOS / Linux（使用 `zig cc`，零额外工具链）**：
  ```sh
  make -C uart-boot/linux clean all CC="zig cc -target riscv64-linux-musl" LDFLAGS="-pthread -static -s"
  make -C usb-fastboot/c clean linux CC="zig cc -target riscv64-linux-musl" LDFLAGS="-static -s"
  make build-fastboot                            # 默认走机身侧面 USB Type-C（自动翻转 CC1/CC2）
  make build-chainload                           # 可选：纯内存冷启链式引导载荷（零闪存写入）
  make build-opengate                            # 可选：路线 A 纯内存 3:2 Open Gate 载荷（7188 B <= 7200 B）
  make -C camera-payload regmatrix-probe         # 可选：纯 RAM RegMatrix col=11 模式码探测（P=5/6/7，各 3740 B <= 7200 B，零 Backup 触碰）
  make -C camera-payload winwv-probe             # 可选：纯 RAM 0x45 定高垂直窗口平移探测（5 组，3752/3776 B <= 7200 B，零 Backup 触碰）
  # 可选固定 Type-C 极性：make build-fastboot TYPEC_CC=cc1   （支持 auto | cc1 | cc2）
  # 如需切回 Multi 15 针前排 USB 2.0：
  # make build-fastboot USB_PORT=multi
  # 也可直接修改 camera-payload/include/r5_config.h 中的 R5_USB_PORT_TYPEC（1=Type-C，0=Multi）
  ```
编译产物全部零外部动态库依赖：
- `uart-boot/linux/duo_uart_boot`（Milk-V Duo RISC-V 静态二进制）
- `usb-fastboot/c/r5_fastboot_cli`（Milk-V Duo RISC-V 静态二进制）
- `camera-payload/build/fastboot.bin`（相机侧 AArch64 裸机只读 Fastboot RAM 载荷，默认 Type-C 版约 `24.3 KiB`，Multi 版约 `23.7 KiB`）
- `camera-payload/build/chainload.bin`（纯内存冷启链式引导载荷，`3348 B`，零闪存写入）
- `camera-payload/build/opengate_mvp1.bin`（路线 A 纯内存 3:2 Open Gate 载荷，AArch64 BCJ + LZMA1 (`lc=0, lp=2, pb=2`) SFX **`7188 B <= 7200 B`**，解压 `10076 B` 至 `0xFE028000`，SHA-256 `b715d491...`，断电即恢复 100% 原厂固件）
- `camera-payload/build/regmatrix_probe_p5_46.bin` / `p6_44.bin` / `p7_43.bin`（独立纯 RAM RegMatrix col=11 传感器模式探测载荷，各未压缩 **`3740 B <= 7200 B`**，零触碰 Backup NVRAM 影子区，需显式运行 `make -C camera-payload regmatrix-probe` 编译）
- `camera-payload/build/winwv_probe_p1_center.bin` / `p2a_top_zaf.bin` / `p2b_top_nozaf.bin` / `p3a_bot_zaf.bin` / `p3b_bot_nozaf.bin`（独立纯 RAM `0x45` 定高垂直窗口平移探测载荷，各未压缩 **`3752/3776 B <= 7200 B`**，零触碰 Backup NVRAM 影子区，需显式运行 `make -C camera-payload winwv-probe` 编译）

#### Fastboot USB 端口编译选项速查

| 编译命令 / 宏配置 | Fastboot (`18d1:4ee0`) 物理端口 | 适用接线方式 |
|---|---|---|
| `make build-fastboot`（默认，`R5_USB_PORT_TYPEC=1`） | **相机机身侧面 USB Type-C**（480 Mbps HS，CC1/CC2 每 `1500 ms` 自动翻转） | Multi 只接后排 4 根 1.8V 串口线；底板 `USB1` 用普通双头 Type-C 线接相机侧面 Type-C 口（正反插均可） |
| `make build-fastboot TYPEC_CC=cc1` 或 `cc2` | **相机机身侧面 USB Type-C**（固定极性，关闭自动翻转） | 同上，仅在需要固定单向极性调试时使用 |
| `make build-fastboot USB_PORT=multi`（`R5_USB_PORT_TYPEC=0`） | **相机 Multi 15 针前排 USB 2.0**（`A1/A2/A3/A5`） | 使用同时引出 Multi 后排串口 + 前排 USB 2.0 的 15 针一体化线缆接底板 `USB1` |

> 上述参数亦可直接编辑 [camera-payload/include/r5_config.h](camera-payload/include/r5_config.h)；`camera-payload/Makefile` 内置 `.cflags.stamp` 追踪，切换 `USB_PORT` / `TYPEC_CC` 无需手动 `clean` 即会自动全量重编并校验产物端口。更多细节见 [camera-payload/README.md](camera-payload/README.md)。

#### 路线 A 纯内存 3:2 Open Gate（`opengate_mvp1.bin`）、Phase-2 Plan A/B 与脱机自启动（零闪存写入）

面向 **Sony A7R V（`ILCE-7RM5`，FW 4.00）** 的纯内存 3:2 Open Gate 载荷 `camera-payload/build/opengate_mvp1.bin`（**`7188 B`** AArch64 BCJ + LZMA1 `lc=0, lp=2, pb=2` SFX `<= 7200 B` Cetus `SPI 1st` 启动窗口预算，SHA-256 `b715d491...`，主机 `sfx_lzma_host` 往返校验通过）。全程仅在相机 DRAM 中注入（**零写入 eMMC / OSPI-NOR，严禁触碰 `0x0119E040..0x0119E33F` 与 `0x01E50710..0x01EC9950` Backup 影子区，断电重启即 100% 恢复原厂固件**），全部 FW 4.00 逆向入口与红线警戒已统一记录于 [r5_fw400_abi.h](camera-payload/include/r5_fw400_abi.h) 与 [docs/INCIDENT_ROUTE_A_BC0015.md](docs/INCIDENT_ROUTE_A_BC0015.md)：

- **已验收模式（12/12 项）与 M1 统一 Plan A（`C01` `0x49` 1.0x FF 3:2）**：`XAVC HS 8K`（`6144×4096` 3:2 10-bit HEVC）与全部 4K 模式（`XAVC HS 4K`、`XAVC S 4K` 8-bit/10-bit、`XAVC S-I 4K`，含常规与 S&Q，实测 60p 621 Mbps 双核无缝）均统一输出原生 **`3072×2048` 3:2** 并提供满屏 3:2 取景与机内回放；`XAVC S HD` 与 61MP 静态照片模式保持 **100% 原厂**。M1 4K（`idx=21/23/24`）指向 **100% 未修改原厂 `RegMatrix col=1`（`Reg 0x0001 = 0x49` 原生 11-bit `0x010B` 全 33 块 2112 行，`RegMatrix` 本体 0 修改，`TC[4]` 保持原厂 `1000`）** + `.rodata` 描述符/双 ZAF 表 cave（`0x00C23EB0..0x00C25B00`，V-OB 精确命中 `142..149`，支持 `GetZafTable` `_z0/_nz` 分发）+ 完整纯 RAM 静态/动态 DPC 坏点屏蔽修复（静态 DPC 运行时只读读取 `Slot 0` 原厂 `DEFDET` + `0x02B1` 学习热像素双表并即时 `1×1 -> 3×3` `ConvThin(rm=18)` 直写硬件非持久 DDX SRAM `76 KB×2`、动态 DPC 切换 `3×3 curve 2`、双管道坏点坐标修正 `crop_x=54 / x0_q=14 / x1_q=324`），已实机验收通过（坏点屏蔽与全画幅 3:2 全模式均正常）。
  - **已知使用边界（M1 统一 4K 3:2 驻留期间）**：
    - **USB Streaming (UVC)**：因所有 4K（含 8-bit `XAVC S 4K`）统一为 3:2，**4K (`2160p`) UVC** 会被 `av-cam.bin` 16:9 32-px 对齐校验拦截不可用；**`1080p`/`720p` UVC 正常，冷重启回原厂即可恢复 4K UVC**。
    - **Proxy 副流与 Aspect Marker**：Proxy 副流仍保持 16:9；开启机内画幅参考线（Aspect Marker）时建议实拍前核对构图。
- **纯 RAM `RegMatrix col=11` 模式码探测与 `0x45` 定高窗口平移突破（Plan B 重启）**：
  - 旧版 `opengate_probe.bin` / `planb_probe.c` 因写入 `0x00BC0015` Backup 影子内存已永久废弃，旧 `P=1..7` 实测全部作废（详见 [docs/INCIDENT_ROUTE_A_BC0015.md](docs/INCIDENT_ROUTE_A_BC0015.md)）。
  - `make -C camera-payload regmatrix-probe`（`P=5/6/7`，`0x46`/`0x44`/`0x43`，各 `3740 B`）在 100% 恢复干净的实机上确认此三码不可用且冷重启零持久化。
  - 随后在全部 20 列 `RegMatrix` 上证明 `WINWV_SZ`（13/13 零误差）与 `WINWV_ST`（9/9 零误差）精确坐标公式，经 Carbon High 审查并先后通过 **`winwv-probe`**（`C0189`/`C0190` 实测 `-400 px` / 理论 `400.96 px`、`NCC=0.9764`）与 **`planb-p2-probe`**（`planb_p2_pdaf` / `planb_p2c_h3168.bin` `4772 B`）全项实机验收：**正式证实 `Reg 0x0001 = 0x45`（`2×2` 全幅 11-bit）可在单帧内完整吐出 `4752×3168`（`1.00×` 无裁切 3:2，24p/25p/30p），且同步 `DDX`/`ScTable +0x95E`（`y_pdaf`）与 `cpapp_ldc_init_sync_cfg`（`ldc_y0=0, ldc_h=3168`）后全帧零黄条、开启机内失真补偿零接缝、零黑边**。**Plan B 硬件层已 100% 闭环通关**，下一里程碑将接入 Stage-2 加载器与 M1 同源 `Slot 0 -> 2×2 ConvThin` 坏点映射，落地真全画幅 `1.00×` **`3840×2560 @ 24p/25p/30p`**（`1.24×` 等比超采）4K 3:2 Open Gate，详见 [docs/PLAN_B_PROBE_FEASIBILITY.md](docs/PLAN_B_PROBE_FEASIBILITY.md)。
- **伴随 `CxxxxM01.XML` 实证结论（Milestone 3b）**：实证确认 `appFw.so` 无任何 XML/`NrtMeta` 符号，全部 XML 生成位于 `/usr/lib/libmpr.so`（`XavcsMovieWriter::ConvertVPCToLevel` -> `NrtMeta` / `std::map 0x3BB220` 与 `TransAspectRatio2String` `0x187E88` 枚举无 `"3:2"`，严格受 `nonRealTimeMeta:ver.2.20` XSD 约束）；`og_patch.c` **有意保留 `CxxxxM01.XML` 名义 `3840×2160` / `7680×4320` 以通过 `NrtMeta` XSD 校验并保障 Log 模式下 `.cube` LUT 嵌入**，**`.MP4` 主文件本身（`tkhd`/`stsd`/`hvcC`/`avcC` SPS）为精确 `3072×2048` / `6144×4096` 3:2 `SAR=1:1` 权威数据源**（已在 `C0162`..`C0173` 实录验证）。
- **脱机开机自动注入（`R5_MODE="opengate"`，非默认）**：出厂默认仍为安全的 **`R5_MODE="readonly"` 只读备份**；如需开机纯串口脱机注入 Open Gate（零 USB Host / Fastboot 依赖、零闪存写入、每启动周期 `opengate.done` 防循环保护、支持 `/boot/r5-duo/opengate_mvp1.bin` FAT32 回退与可选 `OPENGATE_WAIT_BUTTON="1"` `GP7` 按键触发），可使用 `install-to-duo.sh --mode opengate --opengate-payload camera-payload/build/opengate_mvp1.bin`（或随时用 `--mode readonly` 切回默认）。
- 完整三层内存补丁架构、编译参数与上传/注入命令见 [camera-payload/README.md](camera-payload/README.md) 与 [system/README.md](system/README.md)。

### 3. 一键部署到 Milk-V Duo（含 `fastboot.bin`）
通过默认 USB-NCM / RNDIS SSH（`192.168.42.1`）或直接写入挂载的 TF 卡目录，`install-to-duo.sh` 会自动携带 `camera-payload/build/fastboot.bin` 一并部署到 `/mnt/sd/r5-duo/fastboot.bin`（及 `/boot/r5-duo/fastboot.bin`）；出厂默认配置为 **`R5_MODE="readonly"`**（只读备份，绝不自动写入相机闪存）：
```sh
# 方式 A：通过单次 SSH 完整部署到运行中的 Milk-V Duo（默认 R5_MODE="readonly"）
sh system/deploy/install-to-duo.sh --host root@192.168.42.1 --require-binaries

# 方式 B：离线写入本地挂载的 Milk-V Duo rootfs / boot 分区
sh system/deploy/install-to-duo.sh --rootfs-dir /path/to/rootfs --boot-dir /path/to/boot --require-binaries

# 可选：部署并切换到脱机 Open Gate 自动注入模式（可用 --mode readonly 随时切回）
sh system/deploy/install-to-duo.sh --host root@192.168.42.1 --require-binaries --mode opengate --opengate-payload camera-payload/build/opengate_mvp1.bin
```
默认开启 `SW1`（`GP7`）开机按键检测（`ENABLE_MODE_BUTTON="1"`，按下进 Debug/Bridge 模式保留 RNDIS/NCM SSH，松开进工作模式；若在无外部 10 kΩ 上拉电阻的裸板上使用，可在 `/boot/r5-duo/r5-duo.conf` 中设置 `ENABLE_MODE_BUTTON="0"`）。

> **部署后必做：填写本地 `UNLOCK_CODE`**
> 本仓库不内置索尼 BootROM 解锁码，不填写 `UNLOCK_CODE` 相机 BootROM 不会跳转执行 `fastboot.bin` / `opengate_mvp1.bin`。请参考上游仓库 [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE) 获取对应机型的 32 位解锁码，写入 Milk-V Duo 上的 `/boot/r5-duo/r5-duo.conf`（或 `/mnt/sd/r5-duo/r5-duo.conf`）：
> ```sh
> UNLOCK_CODE="0xXXXXXXXX"
> ```
> 写好后保存并 `sync`，之后脱机开机自启会自动读取该配置，无需再从命令行传入 `--unlock-code`。

部署并填好 `UNLOCK_CODE` 后直接断电重启（`readonly` 模式下不插 Multi 线即可看到 **1 Hz 慢闪待机**），完成硬件安全检查后再连接相机。

---

## 脱机使用流程与状态机（零 SSH / 零串口）

1. **开机隔离与自动扩容**：上电瞬间 `GP8 (MULTI_EN) = 0`（1.8V 转换器高阻隔离）、`GP6 (RESET)` 输入高阻；随后自动运行 `duo-expand-rootfs.sh --auto`，新烧录的大容量 SD 卡首次开机自动在线扩满 `/dev/mmcblk0p2`（已扩过则毫秒级跳过，全程无需 SSH）。
2. **本地自检（不碰相机）**：检查 `fastboot.bin`（缺文件立即 **3 闪**）、运行时二进制/串口设备（异常立即 **5 闪**）与可用空间（默认 `BACKUP_SCOPE="full"` 需预留约 `2.1 GiB`，`minimal` 模式为 `64 MiB`，不足立即 **4 闪**，绝不自动删旧备份），随后切换 USB1 到 Host 模式。
3. **标准接线与上电顺序（务必遵守）**：
   - 先确认 **Milk-V Duo 本体 Type-C 已彻底拔空**（不可与底板 `USB1` 同时插线，哪怕另一头悬空也不行）；
   - 在相机**关机状态**下插好 **Multi 后排 1.8V 串口线**（经电平隔离接至 Duo）与 **底板 `USB1` 到相机侧面 USB Type-C 线**（若编译时显式指定 `USB_PORT=multi`，则接 Multi 前排 USB 2.0 引脚 `A1/A2/A3/A5`）；
   - 给 Milk-V Duo 上电（待机呈 **1 Hz 慢闪**，`GP8=0` 隔离），再把相机电源开关打到 **ON**（不要等相机进入拍照模式后再插 `USB1`），系统即自动复位注入并进入 Fastboot 备份。
4. **双哈希冷重读校验与安全收尾**：检测到 `18d1:4ee0` 后切到 **5 Hz 快闪** → 检查看门狗并解析 `oem partition` 精确容量复检空间（不足则先安全重启相机再 **4 闪**）→ 以 `.part` 临时文件写入并同步流式计算 **SHA-256 + SHA-512** → `fsync` + 清页缓存后从 SD 卡冷重读复算双哈希 → 逐字节一致且收到 `OKAY` 才原子提交并生成 `SHA256SUMS.txt` / `SHA512SUMS.txt` / `LAST_STATUS.txt` → 自动重启相机、`GP8=0` 隔离、蓝灯**常亮**并停止探测。

---

## LED 状态灯一览（板载蓝色 LED，`LED_GPIO="auto"`：Duo 64M 为 `440`，Duo 256M 为 `354`）

| 闪烁模式 | 含义 |
|---|---|
| **慢闪（1 Hz）** | 待机就绪：等待相机开机与连线接入（Multi 串口 + 底板 `USB1` 接相机侧面 Type-C，`GP8=0` 隔离态） |
| **快闪（5 Hz）** | 已识别相机，正在备份并执行传输/冷重读双哈希校验（请勿拔线） |
| **常亮** | 只读备份与 SHA-256 + SHA-512 双哈希冷重读校验全部通过，相机已安全重启，可断电拔线 |
| **2 闪 + 停顿** | Debug / 桥接模式（开机时 `SW1` 按下，USB 保持 RNDIS SSH） |
| **3 闪 + 停顿** | 缺少 `fastboot.bin`（`err-payload`） |
| **4 闪 + 停顿** | SD 卡空间不足（自动扩容后仍不够，绝不自动删旧备份，`err-space`） |
| **5 闪 + 停顿** | 相机传输失败或 SD 卡冷重读双哈希校验不匹配（`err-io`） |

---

## 脱机备份产物与校验文件

每次成功完成脱机备份（蓝灯常亮；默认全盘模式 `BACKUP_SCOPE="full"` 实测约 **20 分钟**、总计约 `1.95 GiB`——含 1.85 GiB 传输与 MicroSD 冷重读双哈希校验，建议保证相机电量 `>= 25%`；若只需日常快速备份，可在 `r5-duo.conf` 设 `BACKUP_SCOPE="minimal"` 切回约 **20 秒** 模式）后，SD 卡上 `/mnt/sd/r5-duo/backups/seq_NNNN_YYYYMMDD-HHMMSS/` 会保存一套只读、零覆写、经过传输与清缓存冷重读双哈希校验的完整镜像，同时在 `/mnt/sd/r5-duo/LAST_STATUS.txt`（及 `/boot/r5-duo/LAST_STATUS.txt`）记录最终状态：

| 文件 | 说明 |
|---|---|
| `darwin.txt` / `cetus.txt` / `partitions.txt` | Darwin 看门狗静默校验、Cetus OSPI-NOR JEDEC ID 与完整 18 分区表 |
| `sdm2_partition_table.raw.bin` | eMMC 前 4 扇区（2 KiB）原始 SDM2 分区表 |
| `bootrom.bin` / `cetus_bootrom.bin` | Mira (`CXD90057`) 与 Cetus (`CXD90058`) 各 48 KiB Mask BootROM（含 `0xFFFFB800` 安全信息窗） |
| `emmc_xts_key.bin` / `emmc_xts_key.hex` | 相机内存动态推导出的 64 字节 eMMC AES-256-XTS 密钥（权限 `0600`） |
| `cetus_ospi_nor.bin` | 整颗 Cetus OSPI-NOR 镜像（默认 `full` 模式，通常 `64 MiB`） |
| `emmc_boot0.bin` / `emmc_boot1.bin` | eMMC 硬件引导区 `nflashaB0`（Mira AP `EXBL`/`loader_emmc`）与 `nflashaB1`（按 `EXT_CSD[226]` 精确读取） |
| `nflasha2.bin` / `nflasha2.raw.bin` | 解密后的 20 MiB `nflasha2` FAT12 逻辑镜像（已验 `0x55AA`）与原始密文 |
| `emmc_user_part0..3_*.raw.bin` | 整颗 eMMC 用户区 100% 无损原始镜像（约 `1.74 GiB`，覆盖全部 `nflasha1..nflasha30`，配合 `emmc_xts_key.bin` 可离线秒解任意分区） |
| `coldboot_uart.log` | 备份完成后重启相机被动捕获的 20 秒原厂冷启 Multi 串口日志（`115200 8N1`） |
| `SHA256SUMS.txt` / `SHA512SUMS.txt` | 上述全部产物的双哈希校验清单（USB 线速流式哈希与落盘清缓存冷重读哈希逐字节一致） |

---

## 日常模式切换与常见排障

- **进入 Debug / SSH 模式（`root@192.168.42.1`）**：先**彻底拔空底板 `USB1`**（连另一头悬空的线也不能插），按住载板 **`SW1`（`GP7`）** 给 Milk-V Duo 本体 Type-C 上电（蓝灯呈 **2 闪 + 停顿**），即可通过 USB-NCM / RNDIS SSH 登录或更新文件。
- **切回工作模式（只读备份 / Open Gate 脱机注入）**：**彻底拔空 Duo 本体 Type-C**，确认相机处于**关机状态**，接好 **Multi 后排串口线**（`readonly` 模式还需接**底板 `USB1` → 相机侧面 Type-C 线**；`opengate` 模式仅需 Multi 串口），给 Milk-V Duo 上电看到 **1 Hz 慢闪** 后再打开相机电源。
- **串口救砖（载板 `USB2` 板载 CH343G）**：任何时候均可通过载板 `USB2`（`GP12/GP13 UART0`，`115200 8N1`）进入 Milk-V Duo Linux 控制台，查看 `/mnt/sd/r5-duo/logs/latest.log`、执行 `/opt/r5-duo/bin/duo-usb-host.sh device` 临时切回 USB 网卡，或停止后台服务 `/etc/init.d/S99z-r5-duo-bridge stop` 进行手动调试。
- **常见现象速查**：
  - **Debug 模式下电脑看不到 RNDIS / USB 网卡**：检查底板 `USB1` 是否还插着线（包括悬空线），必须完全拔空后重新上电；
  - **相机一直慢闪不进备份 / 相机红灯闪 12 下**：检查 `/mnt/sd/r5-duo/r5-duo.conf` 中是否已填写有效的 `UNLOCK_CODE="0x..."`（留空时 `LAST_STATUS.txt` 会记录 `WARN: UNLOCK_CODE not set`）；
  - **`fastboot ready` 已打印但 `18d1:4ee0` 未枚举**：确认 `USB1` 接在相机**侧面 Type-C**（若编译了 `USB_PORT=multi` 则应接 Multi 前排 USB 2.0），且是在**相机开机前**已插好线、同时 Duo 本体 Type-C 已彻底拔空；
  - **首次亮 `MULTI_EN` 未开始、第二次亮时串口闪过 `usb 1-1: error -71` 后才进入快闪备份**：属正常自动容错（相机刚开机撞上首次轮询瞬态后走原厂引导，第二轮复位打断原厂 USB 触发 `error -71`，脚本随后自动执行 `reset-host` 恢复端口供电并进入高速备份）；
  - **中途若发生空间不足（4 闪）或传输/校验异常（5 闪）**：脚本会自动发送 `reboot` 重启相机回原厂系统并拉低 `GP8=0` 隔离停机，绝不会循环复位或写入机内闪存。

更完整的系统脚本、引脚定义、部署参数与排障说明见 [system/README.md](system/README.md)、[uart-boot/README.md](uart-boot/README.md)、[usb-fastboot/README.md](usb-fastboot/README.md) 与 [camera-payload/README.md](camera-payload/README.md)。

---

## 免责声明（Disclaimer）

本项目仅提供面向 **Milk-V Duo** 的开源串口 BootROM 纯内存注入（含 Route A 3:2 Open Gate、传感器纯 RAM 探测）与 USB Fastboot 只读备份及校验工具。连接相机 1.8V Multi 接口、运行实验性相机内存载荷或操作相机存储均存在硬件损坏与保修失效风险，使用前请务必确认外部 1.8V 电平隔离电路与引脚连线，任何操作风险均由使用者自行承担。

## 致谢与上游参考（Credits & Upstream）

- [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)：Sony CXD90057 BootROM 串口引导协议与 `"uart_boot 1"` 帧规范（MIT）
- [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware)：A7R V Fastboot 命令白名单、看门狗检查与 `r5-slots` 工作流参考（MIT）
- [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)：Sony BK4 备份容器格式参考（MIT）

## 许可证（License）

- 本仓库 Milk-V Duo 主机侧代码与系统脚本（`uart-boot/`、`usb-fastboot/`、`system/`）依据根目录 [LICENSE](LICENSE) 采用 **MIT License** 开源。
- 本仓库相机侧独立裸机 AArch64 载荷（`camera-payload/`）依据 [camera-payload/LICENSE](camera-payload/LICENSE) 采用 **GPL-2.0-only** 开源，仅通过标准 UART/USB Fastboot 协议与 Milk-V Duo 通信，不含任何索尼原厂固件或硬编码密钥。
- 上述派生与协议参考模块的原始版权声明及许可边界保留于 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
