# P0 安全事故警示：Route A 持久化红线违规（`0x00BC0015` / `planb_probe.c`）

> **强制阅读要求**：本项目后续创建的**每一个 subagent、开发者与审查员**在读取代码或提出任何修改方案之前，**必须首先完整阅读本文档并严格遵守以下红线**。违反本红线者立即终止。

---

## 1. 事故经过（2026-12-21）

在 Sony A7R V（`ILCE-7RM5`，FW 4.00）的 Phase 2 工作中，`planb_probe.c` 为了探测 IMX451 `2×2` 读出模式，擅自写入了 Cetus DRAM 地址 `0x0119E240..0x0119E2BF`。该内存区域**并非纯 RAM 缓冲区**，而是直接绑定在索尼内部 Backup NVRAM 子系统 `0xbc` 上的影子内存（Backup ID **`0x00BC0015`**，128 字节）。

`planb_probe.c` 仅侥幸地把**正常关机保存点** `0x0095CCFC`（`bl 0x0095DE80`）改成了 `nop.w`，以为就能防止写入闪存。但在实机测试 `P=7` 和 `P=2` 时，相机触发了**未被阻断的第二条落盘链路**，导致测试覆写数据被真实写入机内闪存 `nflasha2/BACKUP.BIN`：
- 测 `P=7` 后，纯原厂重启（不接 Duo）依然整屏泛红并崩溃重启；
- 测 `P=2` 后，纯原厂重启（不接 Duo）4K 依然持续出现异常淡黄线条；
- 此前 `P=1..7` 的全部测试环境被持久化脏状态污染，实验结论全部作废。

---

## 2. 精确反汇编根因（`cpapp-b.bin`, `BASE = 0x00108000`）

1. **子系统 `0xbc` 的 5 项 Backup 映射表**（`0x01102188` ID 表 / `0x011021A0` RAM 表 / `0x011021B8` 长度表）：
   - `0x00BC0016` → `0x0119E040` (`0x100` B)
   - `0x00BC0017` → `0x0119E140` (`0x100` B)
   - **`0x00BC0015` → `0x0119E240` (`0x80` B)** ← `planb_probe.c` 修改区
   - `0x00BC0018` → `0x0119E2C0` (`0x40` B)
   - `0x00BC001C` → `0x0119E300` (`0x40` B，SLVS-EC 错误计数)
2. **开机加载链路**：`0x0095CCDC → bl 0x00380F0C`（`cam_imager_senser_copy_bk2shadow`）调用 `0x004E9374`（`Backup_read_multi`）把上述 5 项从 `nflasha2/BACKUP.BIN` 读入 RAM。
3. **两条写入链路**：
   - 链路 1（正常关机）：`0x0095CCFC → bl 0x0095DE80 → bl 0x005333A0`（`Backup_write_multi(0xbc, 0x01102188, 0x011021A0)`）。`planb_probe.c` 只 NOP 了这一处。
   - **链路 2（漏网的 SLVS-EC 报错即时刷盘）**：
     - `0x00380FAC` 为 SLVS-EC 报错监控（含 `IMG:SLVSEC%d OverFlow%d`、`IMG:SLVSEC%d sumErrorCount:%d`、`IMG:Imager ElectrostaticError.`）。
     - 当传感器异常或行高不匹配触发 SLVS-EC 错误时，`0x00381144` 调用 `bl 0x0095E046`。
     - `0x0095E046` 检查 `[0x0119E105] == 1` 且 `[0x0119E300] <= 99` 后，将 `[0x0119E300]` 加 1，随后：
       - `0x0095E06C`: `bl 0x0095DE6A → b.w 0x005333A0`（`Backup_write_multi(0xbc)`，把含 `0x00BC0015` 在内的全部 5 项写入 Backup）；
       - `0x0095E074`: `b.w 0x0095DEB6 → b.w 0x0053346C`（`sync_subsystem(0xbc)`，立刻同步落盘到 `nflasha2/BACKUP.BIN`）；
     - 随后 `0x00381148..0x00381160` 在 `[0x0119E104] == 1` 时打印 `IMG:Imager ElectrostaticError.` 并执行 `str r0, [r0, #0]` 主动崩溃重启。

---

## 3. 铁律（所有后续 Subagent 与审查员必须无条件遵守）

1. **严禁触碰任何与持久化 / Backup NVRAM 绑定的内存地址**：
   - 在任何 Route A 功能或测试载荷中，**绝对禁止**向任何挂接在 `Backup_read_multi` / `Backup_write_multi` / `sync_subsystem` / eMMC / flash 配置文件上的影子内存（包括但不限于 `0x0119E040..0x0119E33F`、`0x00BCxxxx`）写入数据。
   - **禁止**以“我 NOP 了某个保存点”为理由去碰持久化绑定区域——这种侥幸设计一律判定为 **REJECT（P0 阻断）**。
2. **强制穷举持久化交叉引用审计**：
   - 对 `cpapp-b.bin`、`av-cam.bin`、`libmpr.so`、`initrd.img` 的每一处内存写入，开发与审查阶段都必须确认其位于纯代码段、只读常量表或明确与 Backup/NVRAM/闪存无关的临时内存，并给出反汇编/地址区间证明。
3. **未经用户明确授权，严禁任何可能落盘的设计**：
   - 如果任何需求或恢复操作客观上涉及 Backup 或持久层，必须先停下来向用户如实说明并征得明确同意，绝不允许擅自实施或隐瞒风险。
4. **独立恢复载荷原则**：
   - 用于修复本次 `0x00BC0015` 污染的恢复载荷必须与功能载荷完全隔离（独立单用途二进制，不含任何 Open Gate / Plan B 补丁），仅通过索尼官方 Backup 路径无损恢复受损项，并经过 **Gemini Carbon (High)** 逐指令反汇编审查通过后，再交由用户确认。

---

## 4. 实机无损恢复闭环验证（2026-12-21）

- **独立单用途恢复载荷**：`camera-payload/chainload/reset_bc0015.c` 编译产物 `camera-payload/build/opengate_reset_bc0015.bin`（未压缩 `4,060 B <= 7,200 B`，`0` FP/NEON，SHA-256 `788aedd648be6eb013acdf4a603bff41cc4908779629b21167e4354611fe5f33`），独立目标 `make -C camera-payload reset-bc0015`（与 `all` / `chainload` / `opengate` 绝对隔离，不挂钩 `0xFE04EB00`，不修改 `0x0095CCFC`）。
- **双独立终审签发**：经两名独立 **Gemini Carbon (High)** 审查员完成 AArch64 钩子与 Cetus Thumb-2 52 字节 Cave 逐指令二进制终审全部通过。
- **实机执行与 `nflasha2` 回读核验**：在实机执行一次 `opengate_reset_bc0015.bin` 后，通过只读 Fastboot 导出全分区 `verify_nflasha2.bin`（SHA-256 `9e8de193...`）与原始健康备份逐文件比对：
  - `BACKUP.BIN`（`seq=39860`）与 `BACKUP.BAK`（`seq=39861`）中子系统 `0xbc` 全部 5 项（`0x00BC0016`、`0x00BC0017`、`0x00BC0015` 全 `0xFF`、`0x00BC0018`、`0x00BC001C` 全 `0x00`）**100% 逐字节恢复出厂原值**；
  - `nflasha2` 其余 **16 个文件 0 字节差异**；
  - 拔掉 Duo 纯原厂冷启 4K / LiveView / 静态拍照全部恢复正常。
- **违规代码彻底清除与替代方案**：仓库已永久删除 `planb_probe.c`、`r5_planb_probe.h` 与 `opengate-probe` 全部构建规则，并在 `camera-payload/include/r5_fw400_abi.h` 中对 `0x0119E040..0x0119E33F` 标注红线禁写警戒。后续对 `P=5/6/7`（`0x46`/`0x44`/`0x43`）的纯净重测改由独立纯 RAM 载荷 `camera-payload/chainload/regmatrix_probe.c`（`make -C camera-payload regmatrix-probe`）原地修补 `.rodata` `RegMatrix col=11` 并于 `0x00381144` 跳转至原厂安全返回路径 `0x00381170`，零触碰任何 Backup 影子内存。
