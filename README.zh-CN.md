# 戴尔 Latitude 5310 触摸板在 macOS 上的修复：给 VoodooI2CHID 加一个"APIC 借道"模式

[English README（主版本）](README.md)

我这台 Latitude 5310 的 ALPS I2C 触摸板，在 macOS 下一直没法正常用。用官方 VoodooI2C 要么出现中断风暴（整个系统一卡一卡、光标乱跳，偶尔还会自己点击），要么干脆没反应。可同一台机器上 Windows 一直是好的。

这个仓库是对 VoodooI2CHID 的一个小补丁，外加一个 SSDT。装上以后触摸板就正常了：一到四指手势都能用，不再有中断风暴。下面会讲清楚：机器是什么配置，我们试过哪些办法，为什么那些常规办法在这台机器上注定不行，最后用了什么办法，具体改了哪些地方。最后一节是一步步的操作指南，换一台类似的电脑，人或者 AI 都应该能照着做完。

> 先提醒一句：补丁里写死了几个这台机器专用的硬件地址。换别的机器**一定**要先核对（第 5 节教你怎么查）。不要把编好的 kext 直接扔到别的型号上碰运气。

---

## 1. 机器配置

| 部件 | 型号 |
|---|---|
| 笔记本 | 戴尔 Latitude 5310（13 寸） |
| 处理器 | Intel Core i5-10310U（Comet Lake-U，PCH-LP；GPIO 控制器和 Cannon Lake-LP 一样） |
| 内存 | 32 GB |
| 核显 | Intel UHD 620（CML GT2），仿冒成 `0x3EA5`，ig-platform-id 为 `0x3EA50009` |
| 硬盘 | 三星 980 1TB NVMe |
| 无线网卡和蓝牙 | Intel AX200（`8086:2723`），用 itlwm 和 IntelBluetoothFirmware |
| 有线网卡 | Intel I219（IntelMausi） |
| 声卡 | Realtek ALC295 |
| **触摸板** | **ALPS，ACPI 路径 `\_SB.PCI0.I2C1.TPD1`，`_HID` 为 `DELL099F`，走 I2C 上的 HID 协议，厂商号 `0x044E`，产品号 `0x120A`，I2C 地址 `0x2C`** |
| 触摸屏 | `\_SB.PCI0.I2C0.TPL1`，厂商号 `0x1FD2`，产品号 `0x8001`（一直都正常） |
| BIOS 的 ACPI 表 | 厂商 `DELL`，表编号 `CBX3` |

当时的软件环境：

- macOS 26.5.2 Tahoe
- OpenCore 1.0.7（后来升到 1.0.8），机型 `MacBookPro16,1`
- VoodooI2C 2.9.1 官方版，只把其中的 VoodooI2CHID 换成本仓库的修改版
- 用 Xcode 26.5 配合 [acidanthera/MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) 编译

完整的 OpenCore 配置在 [`opencore/config.sanitized.plist`](opencore/config.sanitized.plist)，序列号之类的已经抹掉，请自己生成。戴尔原厂的 ACPI 表在 [`acpi/oem-dell-latitude-5310/`](acpi/oem-dell-latitude-5310/)，旁边附了反编译出来的 `.dsl`。MSDM 和 SLIC 两张表故意没放，因为里面是 Windows 授权信息。

---

## 2. 问题到底出在哪

我在 UEFI Shell 里把 GPIO 寄存器读了出来。脚本是 [`diagnostics/padregs.nsh`](diagnostics/padregs.nsh)，读出来的结果在 [`diagnostics/padregs-latitude5310.txt`](diagnostics/padregs-latitude5310.txt)。一看就明白了。

触摸板的中断线接在 **GPP_B3** 这个引脚上。BIOS 把它配置成下面这样，然后**锁死**了（`PADCFGLOCK`）：

```
GPP_B3 DW0 = 0x80100102
  第 25-26 位 RXEVCFG = 0    -> 电平触发
  第 23 位    RXINV   = 0    -> 没有反相
  第 20 位    GPIROUTIOXAPIC = 1 -> 同时直接接到 IOAPIC
  第 1 位     RXSTATE = 1    -> 空闲时线是高电平
GPP_B3 DW1 = 0x00000033   -> INTSEL = 51（IOAPIC 第 51 号输入）
GPP_B 锁定寄存器 = 0x03FFFFFF -> 第 3 号引脚已锁
```

I2C 上的 HID 设备，中断都是**低电平有效**。引脚又没开反相，所以线路一空闲（高电平），GPIO 控制器就认为"有中断"，而且一直认为有。这就是中断风暴的来源。VoodooGPIO 会去把 `RXINV` 改成 1（或者改成边沿触发），但引脚被锁了，写进去根本不生效。

对比一下触摸屏的引脚 GPP_C23：它的值是 `0x80900102`，`RXINV=1`，而且没上锁。所以触摸屏一直是好的。

Windows 完全不走 GPIO 这条路。它直接用 IOAPIC 第 51 号输入，按低电平有效来处理，所以没问题。

### 试过的办法，以及为什么不行（简要）

| 思路 | 结果 |
|---|---|
| 给 VoodooI2C 开 `force-polling`（轮询模式） | 触摸板能动，但系统照样卡，照样有误触。不能接受。 |
| 让 VoodooGPIO 改反相或者改边沿触发 | 引脚被锁，写了等于没写。读回寄存器确认过。 |
| 用 SSDT 声明 `GpioInt(Edge, ...)` | 一样被锁挡住，引脚还是电平触发、不反相。 |
| 像 Windows 那样直接用 IRQ 51 | macOS 的 AppleAPIC 只管 IOAPIC 的 **0–47** 号输入（`Vector Count = 48`）。VoodooI2C 本身也拒绝大于 `0x2F` 的 APIC 引脚，会退回 GPIO 模式。把这个数量调大也不行，再往上的中断向量已经被 MSI 占用了。 |
| BIOS 隐藏选项"Touch Pad Interrupt Mode"（Setup 变量 `0x2AE`，用 modGRUBShell 改） | 改了，重启，再读寄存器：引脚配置一模一样。这个选项根本不碰这个引脚。 |
| 改 BIOS 解锁引脚 | 做不到：Intel BIOS Guard 和 Boot Guard 都开着（有 KEYM、ACBP、IBBS 清单和 FIT 表）。 |
| 改走 PS/2 | 只要有任何 I2C HID 设备调用 `_DSM`（触摸屏就会调），就会执行 `ECTP(0)`，把嵌入式控制器切到 I2C 模式，而且没有任何地方会切回来。就算把这个调用挡住，PS/2 也还是没反应。 |
| "是 400 kHz 的 I2C 速度有问题" | 不是：I2C0 和 I2C1 的时序参数完全一样，挂在 I2C0 上的触摸屏好好的。 |

---

## 3. 最后的做法："APIC 借道"

macOS 用不了 IOAPIC 第 51 号输入，但 48 以下的输入它用得好好的。所以思路是这样：

1. **用 SSDT 给触摸板分一个空闲的、48 以下的 IOAPIC 输入。** 我选的是 **40 号**（`0x28`），声明成边沿触发，只对 macOS 生效。VoodooI2C 看到的是一个普通的、不超过 0x2F 的 APIC 中断，就会进 APIC 模式，完全不碰 GPIO，GPIO 那边的中断风暴自然就没了。
2. **AppleAPIC 会像对待其他设备一样，把第 40 号表项配置好**：中断向量、目标 CPU 这些都由它填。
3. **修改过的 VoodooI2CHID 把第 40 号表项里的向量和目标 CPU，原样抄到第 51 号表项**（也就是引脚真正接的那一路）。同时把第 51 号设成**低电平有效、边沿触发**，再把第 40 号屏蔽掉。这样以后触摸板一拉低中断线，第 51 号输入就会触发 macOS 以为属于第 40 号的那个中断向量，正好落进 VoodooI2CHID 原本的中断处理函数里。
4. **边沿触发只在下降沿来一次中断。** 而 I2C HID 设备只要还有数据没读完，就会一直把线拉低。所以每读完一次，驱动都会看一下引脚的实际电平（`RXSTATE`，只读）。还是低就接着读，连续最多读 16 次。读满 16 次线还是低，就让出工作线程，1 毫秒后再来，不霸占系统。线回到高电平以后，每 250 毫秒做一次很轻的检查：只读这一个寄存器，看有没有漏掉的边沿。空闲时完全不碰 I2C 总线。

为什么第 51 号不直接用电平触发？也可以，但万一出点状况（比如线卡在低电平），电平触发会无限重复触发，等于在 APIC 这边又造了一次中断风暴。边沿触发加"线低就接着读"的组合，不会出现这种情况。

### 驱动里的安全检查

下面这些条件**全部**满足时，借道模式才会启用。只要有一条不满足，驱动的行为就和官方原版完全一样：

- 设备的 ACPI 名字是 `DELL099F`；
- VoodooI2C 把它放进了 APIC 模式，分到的中断号在 16 到 47 之间；
- 引脚的 DW0 显示它确实接到了 IOAPIC（第 20 位）；
- 目标输入号是从引脚自己的 DW1（INTSEL）里读出来的，不是写死的；它必须不小于 48，并且这颗 IOAPIC 确实有这么多输入（用 IOAPIC 版本寄存器核对）；
- 第 40 号表项的中断向量正常、投递模式是固定模式，而且不是中断重映射格式（第 48 位）；
- 写完以后把两个表项都读回来核对，不对就重试一次，还不对就干净地放弃。

访问 IOAPIC 的索引和数据寄存器时，全程持有自旋锁并关中断。两段寄存器都按不可缓存的方式映射，其中 GPIO 那一页是**只读**映射：那一页归 VoodooGPIO 管，我们只看一眼 `RXSTATE`。

重新写表项的时机在 `startInterrupt()` 里。开机和每次唤醒都会走到这里，而且是在 AppleAPIC 打开中断源之后、发送 HID 复位命令之前，所以复位产生的那次中断不会丢。

### 效果

- 一到四指手势全都正常：滚动、调度中心、应用展示，BetterTouchTool 自定义的手势也行。
- 不碰触摸板的时候，中断计数纹丝不动。开机后前 7 分钟，`kernel_task` 一共只用了大约 35 秒 CPU（要是有中断风暴，会是好几分钟）。
- **还没测：睡眠和唤醒。** 代码里有唤醒后重新配置的逻辑，但写这份文档时还没实际测过。

---

## 4. 具体改了什么

驱动的改动只在 VoodooI2CHID 的两个文件里。差异文件是 [`apic-alias.patch`](apic-alias.patch)，基于 VoodooI2CHID 的 `a478fd6` 提交（也就是 VoodooI2C v2.9.1 带的那个版本）。改好的完整源码在 [`VoodooI2CHID/`](VoodooI2CHID/)。

| 文件 | 改动 |
|---|---|
| `VoodooI2CHIDDevice.hpp` | 新增成员变量（开关、寄存器映射、锁、补读定时器、计数器）和几个辅助函数 |
| `VoodooI2CHIDDevice.cpp` | `handleStart()`：在 `startInterrupt()` 之前调用 `setupApicAlias()`。`startInterrupt()`：`enable()` 之后马上写借道表项。`stopInterrupt()`：先屏蔽。`interruptOccured()`：每次读完后补读。`releaseResources()`：清理。文件末尾是新加的这些函数。 |

写死的常量在 `.cpp` 文件末尾：

```c
#define ALIAS_HID_NAME      "DELL099F"
#define ALIAS_IOAPIC_PHYS   0xFEC00000ULL   // IOAPIC 基地址，来自 MADT 表
#define ALIAS_PAD_DW0_PHYS  0xFD6E07C0ULL   // GPP_B3 的 PADCFG DW0 物理地址
#define ALIAS_MAX_READS     16
#define ALIAS_RECHECK_MS    1
#define ALIAS_WATCHDOG_MS   250
```

驱动会在 `ioreg` 里触摸板设备下面挂几个属性，方便确认它在干活：

- `apic-alias`：是否启用
- `apic-alias-src-gsi`：借用的输入，这里是 40
- `apic-alias-dst-gsi`：真正的输入，这里是 51
- `apic-alias-irqs`：中断次数
- `apic-alias-drain-reads`：线一直拉低时额外读取的次数

后两个计数大约每 8 秒刷新一次。

**ACPI 部分**（[`acpi/SSDT-TPD1-APICALIAS.dsl`](acpi/SSDT-TPD1-APICALIAS.dsl)）：只在 macOS 下替换 `TPD1._CRS`，返回原来的 I2C 资源（`SBFB`），再加上 `Interrupt(Edge, ActiveHigh) {40}`。其他系统下照常调用原来的方法，它被改名成了 `XCRS`。这需要在 OpenCore 里加一条 ACPI 改名补丁，已经放在 [`opencore/config-snippet.plist`](opencore/config-snippet.plist)：

| 字段 | 值 |
|---|---|
| Comment | TPD1 _CRS to XCRS |
| Base | `\_SB.PCI0.I2C1.TPD1._CRS` |
| Find | `5F435253`（即 `_CRS`） |
| Replace | `58435253`（即 `XCRS`） |
| Count | 1 |
| TableSignature | `DSDT` |

`Base` 这一项很关键。不填的话，会把整个 DSDT 里所有的 `_CRS` 都改掉。

OpenCore 里其他和这件事有关的设置：

- VoodooI2C 2.9.1 用官方版，包括它自带的 VoodooGPIO、VoodooI2CServices、VoodooInput 插件，只替换 `VoodooI2CHID.kext`。
- 任何地方都**不要**有 `force-polling`。
- 不要有禁用 `TPD1` 的 SSDT 或 `_STA` 补丁。关掉 VoodooPS2Trackpad，保留 VoodooPS2Keyboard。
- 常规的"阻止苹果 I2C 驱动抢占控制器"内核补丁（CoolStar 那几条）保持开启。

---

## 5. 在别的笔记本上照着做（分步指南）

这一节写得尽量直白，照着一步步做就行。每一步都写了要检查什么、检查不通过怎么办。**开始之前，先在 U 盘上留一份能正常启动的 EFI。**

### 第 0 步：先确认你是不是同一类问题

下面几条**全部**符合，才是同一种情况：

- 触摸板是 I2C HID 设备，在 VoodooI2C 的 GPIO 模式下出现中断风暴（或者完全没反应），但在 Windows 下正常。
- DSDT 里，触摸板的 `_CRS` 既可能返回 `GpioInt` 资源，也可能返回 `Interrupt`（APIC）资源。找类似这样的代码：`If (TPDM == Zero) { Return (ConcatenateResTemplate (SBFB, SBFG)) } Return (ConcatenateResTemplate (SBFB, SBFI))`。
- BIOS 给的 APIC 中断号**不小于 48**。VoodooI2C 的日志或者 ioreg 会显示：因为引脚号大于 0x2F，退回了 GPIO 模式。

如果 APIC 中断号小于 48，这些都用不着：官方 VoodooI2C 自己就会走 APIC 模式。

### 第 1 步：找到引脚和它的寄存器

1. 在 DSDT 里找触摸板用的是哪个引脚。戴尔机器上是 `_INI` 里的 `GPDI`（`INT1 = GNUM (GPDI)`、`INT2 = INUM (GPDI)`）。这台机器上 `GPDI = 0x04010003`，代表 GPP_B 组第 3 号引脚。实际值可以在 UEFI Shell 里用 `dmem` 从内存读，也可以看 DSDT 里 `OperationRegion (GNVS ...)` 的定义。
2. 算出这个引脚 `PADCFG DW0` 的物理地址。Cannon Lake-LP / Comet Lake-LP 的算法：
   - `SBREG_BAR` 一般是 `0xFD000000`（看 DSDT 里的 `SBRG`）。
   - 地址 = `SBREG_BAR + (分区端口号 << 16) + PADCFG 偏移 + 引脚序号 × 0x10`。
   - 分区端口号（CNP-LP）：0 号分区是 `0x6E`（GPP_A、GPP_B 等），1 号分区是 `0x6D`，4 号分区是 `0x6A`（GPP_C 等），5 号分区是 `0x69`。
   - CNP-LP 的 PADCFG 偏移是 `0x600`。引脚序号从分区开头算起：GPP_A 有 25 个引脚，所以 GPP_B3 是 25 + 3 = 28。0x600 + 28 × 0x10 = **0x7C0**，得到 `0xFD6E07C0`。
   - 引脚表在 VoodooGPIO 的 `CannonLake-LP/VoodooGPIOCannonLakeLP.hpp` 里（`cnllp_community*_gpps`）。表里有每组的起始序号（GPP_B 是 25 到 50），以及 GPIO 编号的起点：GPP_B 从 32 开始，所以 GPP_B3 是 GPIO 35 号；GPP_C23 是 256 + 23 = 279 号。
   - 每组的锁定寄存器在 `分区基址 + 0x80 + 组号 × 8`（GPP_B 是第 1 组，所以是 `0x88`）。HOSTSW_OWN 寄存器在 `0xB0 + 组号 × 4`。
3. 进 UEFI Shell（OpenCore 自带的 OpenShell 就行），**只读**地把寄存器读出来。把 [`diagnostics/padregs.nsh`](diagnostics/padregs.nsh) 里的地址改成你的再运行，结果会写到同目录的 `padregs.txt`。也可以手动读：`mm 0xFD6E07C0 -w 4 -MMIO -n`。
4. 解读 DW0：
   - 第 20 位必须是 1（接到了 IOAPIC）。是 0 的话，这个办法用不了。
   - 第 23 位（RXINV）是 0，同时线路是低电平有效，这就是中断风暴的原因。
   - 看这一组的锁定寄存器（地址见上面；第 n 位对应这一组的第 n 号引脚）。如果你的引脚**没有**上锁，可能根本不需要这个补丁：让 VoodooGPIO 去改反相，看风暴会不会消失。
5. DW1 的第 0 到 6 位是 INTSEL，就是引脚接到的 IOAPIC 输入号，必须不小于 48。驱动会自己读这个值，你只需要知道它是多少。

### 第 2 步：找到 IOAPIC

- 读 MADT 表（就是 `APIC` 表，用 `iasl` 反编译）。找 I/O APIC 那一项：地址（一般是 `0xFEC00000`）和中断号起点（应该是 0）。
- 确认没有 DMAR 表，也就是没开 VT-d 的中断重映射。万一开了，驱动也会拒绝启用。
- BIOS 设置里如果有类似"IOAPIC 24-119 Entries"的选项，必须**打开**，不然第 51 号输入根本不存在。

### 第 3 步：挑一个空闲的 IOAPIC 输入 k（16 到 47 之间）

运行 [`diagnostics/check-apic-alias.sh`](diagnostics/check-apic-alias.sh)，输出的第 3 部分会列出 macOS 已经在用的输入号。挑一个 16 到 47 之间、满足下面三条的数字：

- 不在这个列表里；
- Windows 里也没有设备在用（设备管理器 → 查看 → 依类型排序资源 → 中断请求）；
- 没有被 DSDT 的 `_PRT` 固定分给某个 PCI 设备的传统中断线。这台机器上所有设备都用 MSI，所以不是问题，40 号是空的。

### 第 4 步：改驱动并编译

1. 下载源码：
   ```bash
   git clone --recursive https://github.com/VoodooI2C/VoodooI2C.git
   cd VoodooI2C && git checkout v2.9.1 && git submodule update --init --recursive
   git clone https://github.com/acidanthera/MacKernelSDK.git
   ```
   如果子模块更新时报"transport 'file' not allowed"，改用 `git -c protocol.file.allow=always submodule update --init --recursive`。
2. 打补丁：
   ```bash
   cd "VoodooI2C Satellites/VoodooI2CHID"
   git apply /本仓库的路径/apic-alias.patch
   cd ../..
   ```
3. 修改 `VoodooI2CHIDDevice.cpp` 末尾的三个常量：
   - `ALIAS_HID_NAME`：你的触摸板在 `_INI` 执行**之后**的 `_HID`，也就是 ioreg 里显示的设备名；
   - `ALIAS_IOAPIC_PHYS`；
   - `ALIAS_PAD_DW0_PHYS`。
4. 只编译 HID 这个 kext。需要完整的 Xcode，光有命令行工具不行：
   ```bash
   xcodebuild -workspace VoodooI2C.xcworkspace -scheme VoodooI2CHID -configuration Release -derivedDataPath build
   ```
   产物在 `build/Build/Products/Release/VoodooI2CHID.kext`。编这一个不需要 VoodooInput。

### 第 5 步：改 SSDT

修改 [`acpi/SSDT-TPD1-APICALIAS.dsl`](acpi/SSDT-TPD1-APICALIAS.dsl)：

- 把设备路径 `_SB.PCI0.I2C1.TPD1` 改成你的。
- `SBFB` 必须是你的设备里 I2C 资源模板的名字，去 DSDT 里核对。
- 把 `Interrupt (...) { k }` 里的数字改成你挑的空闲输入 k。保持**Edge、ActiveHigh** 不变：这只是让 AppleAPIC 去配置第 k 号表项，真正的线路配置（第 51 号）由驱动来写。

用 `iasl SSDT-TPD1-APICALIAS.dsl` 编译，把 `.aml` 放进 `EFI/OC/ACPI`。

### 第 6 步：改 OpenCore 配置

1. 在 `ACPI → Add` 里加上这个 SSDT。
2. 加上 `_CRS → XCRS` 改名补丁，`Base` 要填对（见第 4 节的表格）。用之前先核对 DSDT：从触摸板 `_CRS` 方法的起点往后找，第一个 `_CRS` 应该就是这个方法自己的名字。在 `.aml` 里它长这样：`14 xx 5F 43 52 53`（方法操作码、长度、`_CRS`）。
3. 用你编出来的 `VoodooI2CHID.kext` 替换 `EFI/OC/Kexts` 里的那个，其他保持 VoodooI2C 官方版。
4. 删掉 `force-polling`、任何"禁用触摸板"的 SSDT 或 `_STA` 补丁，以及以前自己改的 VoodooGPIO。
5. 用和 OpenCore 版本对应的 `ocvalidate` 检查一遍配置。

### 第 7 步：重启并验证

```bash
sh diagnostics/check-apic-alias.sh TPD1
```

应该看到：

- `"Interrupt Mode" = "APIC"`
- `"apic-alias" = Yes`，`apic-alias-src-gsi` 等于你挑的 k，`apic-alias-dst-gsi` 等于你的 INTSEL（这里是 51）
- 用触摸板时 `apic-alias-irqs` 在涨，不碰时不涨

如果没有 `apic-alias` 这个属性，说明驱动判断条件不满足、没有启用，并且在日志里写了原因。日志要用 `sudo` 才看得到：

```bash
sudo log show --last boot --predicate 'eventMessage CONTAINS "APIC alias"'
```

| 日志内容 | 含义和处理办法 |
|---|---|
| `nub is not in APIC mode` | SSDT 或改名补丁没生效，或者 k 大于 47。查一下设备的 `IOInterruptSpecifiers`。 |
| `unexpected source GSI` | k 不在 16 到 47 之间。 |
| `sanity check failed (IOxAPIC route 0)` | `ALIAS_PAD_DW0_PHYS` 地址算错了，或者这个引脚没有接到 IOAPIC。 |
| `dst GSI` 小于 48，或者大于 MRE | 引脚地址错了，或者 BIOS 里"IOAPIC 24-119"选项没开。 |
| `RTE k not usable` | 第 k 号表项不是预期的样子（开了中断重映射？别的设备也在用 k？），换一个 k。 |
| `verify failed` | 有别的东西在写 IOAPIC。理论上不该出现，请提问题反馈。 |

如果触摸板能用，但系统还是有点卡，对比一下 `apic-alias-drain-reads` 和 `apic-alias-irqs`。用触摸板时，每次中断多读几次是正常的。不碰触摸板时这个数还在大幅增长，说明中断线卡在了低电平，要去查触摸板的供电和复位流程。

---

## 仓库里的文件

```
apic-alias.patch                  驱动的全部改动，基于 VoodooI2CHID a478fd6
VoodooI2CHID/                     改好的 VoodooI2CHID 完整源码（可直接替换 VoodooI2C v2.9.1 里的同名目录）
bin/VoodooI2CHID.kext             我编好的版本（Release，x86_64）。只适用于 BIOS 布局相同的 Latitude 5310！
acpi/SSDT-TPD1-APICALIAS.dsl/.aml 本方案的 SSDT
acpi/opencore-ssdts/              这台机器用的其他 SSDT（EC、USBX、PLUG、PMC、AWAC、PNLF、HPET、USB 复位）
acpi/oem-dell-latitude-5310/      戴尔原厂 ACPI 表（.aml）和反编译出来的 DSDT、SSDT（.dsl）
opencore/config.sanitized.plist   完整 OpenCore 配置，已抹掉序列号
opencore/config-snippet.plist     只包含本方案需要的那几项
diagnostics/padregs.nsh           读引脚寄存器的 UEFI Shell 脚本（只读）
diagnostics/padregs-latitude5310.txt   我这台机器读出来的结果
diagnostics/check-apic-alias.sh   macOS 下的检查脚本（只读）
```

## 致谢和许可

- [VoodooI2C](https://github.com/VoodooI2C/VoodooI2C)，作者 Alexandre Daoud、CoolStar 和其他贡献者。VoodooI2CHID 采用 GPL-2.0 许可，本补丁也一样（见 `LICENSE`）。
- [OpenCore](https://github.com/acidanthera/OpenCorePkg)、[MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)，来自 acidanthera。
- 排查过程、寄存器读取和补丁，是我和 Claude（Anthropic 的 AI）花了好几轮长对话一起完成的。其中几个设计细节（在复位前重新配置、补读次数上限、不可缓存映射）来自 Gemini 的一轮审查意见。

不提供任何担保。这个驱动会从 kext 里直接写 IOAPIC 寄存器。在我这台机器上没问题；用在你的机器上之前，请先读完第 5 节。
