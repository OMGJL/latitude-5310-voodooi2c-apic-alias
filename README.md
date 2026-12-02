# Dell Latitude 5310 trackpad on macOS: the "APIC alias" fix for VoodooI2CHID

[中文版 README](README.zh-CN.md)

The ALPS I2C trackpad on my Latitude 5310 never worked properly under macOS. With the stock VoodooI2C it either flooded the system with interrupts (everything stutters, the cursor jumps, sometimes phantom clicks), or it did nothing at all. Windows was fine the whole time.

This repo is a small patch to VoodooI2CHID plus one SSDT that makes it work. It's been running well with 1 to 4 finger gestures and no interrupt flood. A second set of fixes in the same patch makes the two separate physical buttons under the pad behave (section 3b): no more one-click-becomes-four. Below is what the machine is, what we tried, why the obvious fixes can't work on this laptop, and exactly what we changed. The last part is a step-by-step guide that you (or an AI agent) should be able to follow on a similar laptop.

> Heads up: the patch has a few hardware addresses baked in for this exact laptop. On another machine you **must** check them first (section 5 shows how). Don't drop the prebuilt kext onto a different model and hope.

---

## 1. The machine

| Part | What it is |
|---|---|
| Laptop | Dell Latitude 5310 (13", non 2-in-1 chassis has the same trackpad) |
| CPU | Intel Core i5-10310U (Comet Lake-U, PCH-LP; GPIO is Cannon Lake-LP style) |
| RAM | 32 GB |
| iGPU | Intel UHD 620 (CML GT2), spoofed as `0x3EA5`, ig-platform-id `0x3EA50009` |
| SSD | Samsung 980 1TB NVMe |
| Wi-Fi / BT | Intel AX200 (`8086:2723`), itlwm + IntelBluetoothFirmware |
| Ethernet | Intel I219 (IntelMausi) |
| Audio | Realtek ALC295 |
| **Trackpad** | **ALPS, ACPI `\_SB.PCI0.I2C1.TPD1`, `_HID` = `DELL099F`, HID-over-I2C, VID `0x044E` PID `0x120A`, I2C address `0x2C`** |
| Touchscreen | `\_SB.PCI0.I2C0.TPL1`, VID `0x1FD2` PID `0x8001` (worked fine all along) |
| BIOS ACPI | OEM `DELL`, table ID `CBX3` |

Software when this was done:

- macOS 26.5.2 Tahoe
- OpenCore 1.0.7 (later 1.0.8), SMBIOS `MacBookPro16,1`
- VoodooI2C 2.9.1 (official), with VoodooI2CHID replaced by the patched one in this repo
- Built with Xcode 26.5 against [acidanthera/MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)

The full sanitized OpenCore config is in [`opencore/config.sanitized.plist`](opencore/config.sanitized.plist) (serials removed, generate your own). The original Dell ACPI tables are in [`acpi/oem-dell-latitude-5310/`](acpi/oem-dell-latitude-5310/), with `.dsl` disassembly next to them. MSDM and SLIC were left out on purpose because they contain Windows licensing data.

---

## 2. The actual problem

I dumped the GPIO registers from a UEFI shell, using [`diagnostics/padregs.nsh`](diagnostics/padregs.nsh), with results in [`diagnostics/padregs-latitude5310.txt`](diagnostics/padregs-latitude5310.txt). That showed what's going on.

The trackpad's interrupt line is on pad **GPP_B3**. The BIOS configures it like this and then **locks** the pad config (`PADCFGLOCK`):

```
GPP_B3 DW0 = 0x80100102
  bit 25-26 RXEVCFG = 0   -> level triggered
  bit 23    RXINV   = 0   -> NOT inverted
  bit 20    GPIROUTIOXAPIC = 1 -> also wired straight into the IOAPIC
  bit 1     RXSTATE = 1   -> line sits high when idle
GPP_B3 DW1 = 0x00000033  -> INTSEL = 51 (IOAPIC input 51)
GPP_B lock = 0x03FFFFFF  -> pad 3 is locked
```

HID-over-I2C interrupts are **active low**. Without the inverter, the GPIO controller sees "interrupt!" the whole time the line is idle. That's the interrupt flood. VoodooGPIO tries to set `RXINV=1` (and edge mode), but the pad is locked, so those writes go nowhere.

For comparison, the touchscreen pad (GPP_C23) is `0x80900102`. It has `RXINV=1` and isn't locked, which is why the touchscreen always worked.

Windows doesn't use the GPIO path at all. It uses IOAPIC input 51 directly, active low. That's fine for Windows.

### Things we tried and why they don't work (short version)

| Idea | Result |
|---|---|
| `force-polling` in VoodooI2C | Trackpad moves, but the system still stutters and still gets ghost input. Not acceptable. |
| Let VoodooGPIO flip RXINV / switch to edge | Pad is locked, the writes are ignored. Confirmed by reading the registers back. |
| SSDT that declares `GpioInt(Edge, ...)` | Same lock, same result. The pad stays level/non-inverted. |
| Use the APIC interrupt (IRQ 51) like Windows | macOS's AppleAPIC only manages IOAPIC inputs **0–47** (`Vector Count = 48`). VoodooI2C itself refuses APIC pins above `0x2F` and falls back to GPIO. Raising the count isn't possible either, since the vectors above it are used for MSI. |
| BIOS hidden option "Touch Pad Interrupt Mode" (Setup var `0x2AE`, via modGRUBShell) | Changed it, rebooted, dumped registers: pad config identical. It doesn't touch this pad. |
| Patch the BIOS to unlock the pad | Not possible: Intel BIOS Guard + Boot Guard are on (KEYM/ACBP/IBBS manifests, FIT). |
| Use the trackpad over PS/2 instead | Any HID-I2C `_DSM` call (the touchscreen triggers one) runs `ECTP(0)`, which switches the EC to I2C mode, and nothing switches it back. Even with that blocked, PS/2 gave no response. |
| "It's the 400 kHz I2C speed" | No: I2C0 and I2C1 have identical timings, and the touchscreen on I2C0 is fine. |

---

## 3. What we did instead: the "APIC alias"

macOS can't use IOAPIC input 51. But it's happy to use an input below 48. So:

1. **An SSDT gives the trackpad a spare, unused IOAPIC input** below 48. I used **40** (`0x28`), declared edge-triggered, on macOS only. VoodooI2C sees a normal APIC interrupt ≤ 0x2F and goes into APIC mode. GPIO is never touched, so no flood from that side.
2. **AppleAPIC programs IOAPIC entry 40** for us (vector, destination CPU, and so on), just like for any other device.
3. **The patched VoodooI2CHID copies entry 40's vector and destination into entry 51**, the input the pad is really wired to. It sets entry 51 to **active-low + edge**, then masks entry 40. From now on, when the trackpad pulls the line low, input 51 fires the interrupt vector that macOS thinks belongs to input 40. That lands right in VoodooI2CHID's normal interrupt handler.
4. **Edge-triggered means we only get one interrupt per falling edge.** HID-over-I2C keeps the line low as long as it has more reports queued, so after every read the driver checks the pad's raw level (`RXSTATE`, read-only access). If the line is still low, it reads again, up to 16 reads in a row. If it's still low after that, it schedules a re-check in 1 ms instead of hogging the work loop. When the line is high, a cheap 250 ms watchdog just looks at that one register in case an edge was missed. It doesn't do any I2C traffic when idle.

Why not just use level-triggered on 51? We could, but if anything goes wrong (line stuck low), a level-triggered input re-fires forever. That's the same storm again, just on the APIC side. Edge plus "drain while low" can't storm.

### Safety checks in the driver

The alias only turns on if **all** of these are true. Otherwise the driver behaves exactly like stock VoodooI2CHID:

- the device's ACPI name is `DELL099F`
- VoodooI2C put it in APIC mode, and its interrupt is between 16 and 47
- the pad's DW0 says it's routed to the IOAPIC (bit 20)
- the target input comes from the pad itself (DW1 INTSEL), so it isn't hardcoded; it must be ≥ 48 and exist on this IOAPIC (checked against the IOAPIC version register)
- entry 40 has a sane vector, fixed delivery mode, and isn't in interrupt-remapping format (bit 48)
- after writing, it reads both entries back and verifies them. It retries once, and gives up cleanly if that fails.

IOAPIC index/data accesses happen under a spinlock with interrupts disabled. Both MMIO regions are mapped uncached, and the GPIO page is mapped **read-only** (VoodooGPIO owns that page; we only peek at `RXSTATE`).

The entries get reprogrammed in `startInterrupt()`. That runs at boot and after every wake, right after AppleAPIC enables the source and before the HID reset is sent, so the reset's interrupt isn't lost.

### Results

- 1, 2, 3, 4 finger gestures all work (scrolling, Mission Control, App Exposé, BetterTouchTool custom gestures).
- Idle interrupt count doesn't move. `kernel_task` used about 35 s of CPU in the first 7 minutes after boot (a storm would be minutes).
- **Sleep/wake: can't be tested on this laptop.** S3 resume is broken in this Dell's firmware: even Windows with the BIOS forced to S3 never wakes, it cold boots. And macOS can't use Modern Standby. The driver re-arms the alias in `startInterrupt()` on wake, but that path has never run here.

---

## 3b. Second problem: the two physical buttons

With the interrupt fixed, gestures were perfect, but the two separate buttons under the pad misbehaved:

- One click on the left button, **without** a finger on the pad, became 3–4 clicks (one click in a text field selected the whole paragraph).
- The right-click menu popped up and disappeared straight away.
- Pressing and holding the left button and *then* dragging a finger gave a few extra clicks before the drag took over.
- With a finger already resting on the pad, clicks and drags were normal.

It felt like a "storm", but it wasn't one. I recorded every raw I2C report and what VoodooI2C did with it, using two ring buffers in the driver; the patch is in [`diagnostics/button-debug/`](diagnostics/button-debug/). That showed the hardware and the interrupt path deliver every press and every release, and the kernel stays idle. The extra clicks were made further up, in VoodooI2C:

1. **Stale finger count.** This pad reports its buttons as Button 2/3 in the touchpad report (report 8, no Button 1). A button-only report has ContactCount = 0. VoodooI2C only updates its "current contact count" when ContactCount is non-zero, so after any touch it kept saying "1 finger" (or 2). While a button was held the pad repeats its report every ~6 ms, so every 6 ms the virtual Magic Trackpad got "one finger, not touching", and the virtual trackpoint (which carries separate buttons in VoodooInput) got "left button down". macOS saw the two devices disagree 160 times a second and made several clicks out of it. With a real finger on the pad the two agree, which is why that case worked.
2. **Switch bounce.** One recorded click: release, re-press 10 ms later, release 15 ms later. That's a double click from one press.
3. **Typing filter.** VoodooI2C drops touchpad reports for a short time after a key press. That also dropped button reports. The pad sends a release exactly once, so a dropped release would leave the button stuck down.
4. **Empty reports.** During multi-finger touches the pad sends 2-byte reports with no payload (`02 00`, the "nothing to report" packet of the HID-over-I2C spec). Stock VoodooI2C passes them up as a 0-byte report, which re-forwards the previous frame. My first fix for (1) treated them as "no fingers" and broke 2–4 finger gestures, which is how I found them.

Fixes (all in VoodooI2CHID, VoodooI2C core untouched):

- A report-8 frame with ContactCount 0 that isn't a hybrid-mode continuation (the driver isn't in the middle of a frame) resets the contact count to 0 and marks all contacts invalid.
- While no finger is down, identical repeated frames aren't forwarded; only the first one and button changes are.
- 30 ms debounce: a press within 30 ms of that button's release is ignored. While held, the pad keeps reporting, so a swallowed press comes back after the window instead of getting stuck.
- The typing filter never drops a report that has a button down, or the release of a held button.
- `getInputReport()` drops reports of 2 bytes or less (Linux's i2c-hid does the same).

Result: single clicks, double clicks, right click, click-and-drag with either release order, and 1–4 finger gestures all behave normally.

---

## 4. What exactly changed

All the driver changes are in four files of VoodooI2CHID. The diff is [`apic-alias.patch`](apic-alias.patch), applied against VoodooI2CHID commit `a478fd6` (the one VoodooI2C v2.9.1 ships). The patched source is in [`VoodooI2CHID/`](VoodooI2CHID/).

| File | Change |
|---|---|
| `VoodooI2CHIDDevice.hpp` | New members (`apic_alias`, mappings, lock, drain timer, counters) and helper methods |
| `VoodooI2CHIDDevice.cpp` | `handleStart()`: calls `setupApicAlias()` before `startInterrupt()`. `startInterrupt()`: programs the alias right after `enable()`. `stopInterrupt()`: masks it first. `interruptOccured()`: drains after each read. `releaseResources()`: tears down. Plus the new functions at the end of the file. `getInputReport()`: drops empty 2-byte reports (section 3b). |
| `VoodooI2CMultitouchHIDEventDriver.hpp` | Debounce timestamps and "last forwarded frame" state |
| `VoodooI2CMultitouchHIDEventDriver.cpp` | The button fixes from section 3b: zero-contact frame reset, repeat suppression, `debounceButton()`, typing-filter exemption |

The button fixes don't depend on the APIC alias and aren't specific to this laptop. They only do anything on a pad that reports separate buttons (Button 2/3) in its touchpad report.

Hardcoded constants, at the bottom of the `.cpp`:

```c
#define ALIAS_HID_NAME      "DELL099F"
#define ALIAS_IOAPIC_PHYS   0xFEC00000ULL   // IOAPIC base, from MADT
#define ALIAS_PAD_DW0_PHYS  0xFD6E07C0ULL   // PADCFG DW0 of GPP_B3
#define ALIAS_MAX_READS     16
#define ALIAS_RECHECK_MS    1
#define ALIAS_WATCHDOG_MS   250
```

The driver shows what it's doing in `ioreg` under the trackpad device: `apic-alias`, `apic-alias-src-gsi` (40), `apic-alias-dst-gsi` (51), `apic-alias-irqs` (interrupt count), and `apic-alias-drain-reads` (extra reads while the line stayed low). The two counters refresh about every 8 seconds.

**ACPI side** ([`acpi/SSDT-TPD1-APICALIAS.dsl`](acpi/SSDT-TPD1-APICALIAS.dsl)): it replaces `TPD1._CRS` on macOS only. It returns the original I2C resource (`SBFB`) plus `Interrupt(Edge, ActiveHigh) {40}`. On other OSes it calls the original method, now renamed `XCRS`. This needs one OpenCore ACPI patch, which is in [`opencore/config-snippet.plist`](opencore/config-snippet.plist):

| Key | Value |
|---|---|
| Comment | TPD1 _CRS to XCRS |
| Base | `\_SB.PCI0.I2C1.TPD1._CRS` |
| Find | `5F435253` (`_CRS`) |
| Replace | `58435253` (`XCRS`) |
| Count | 1 |
| TableSignature | `DSDT` |

The `Base` matters. Without it you'd rename every `_CRS` in the DSDT.

Other OpenCore settings that matter for this:

- VoodooI2C 2.9.1 official, including its VoodooGPIO / VoodooI2CServices / VoodooInput plugins. Only `VoodooI2CHID.kext` is swapped.
- **No** `force-polling` property anywhere.
- No SSDT or patch disabling `TPD1`. VoodooPS2Trackpad disabled (VoodooPS2Keyboard stays).
- The usual Apple I2C blockers ("Prevent Apple I2C kexts from attaching", the CoolStar kernel patches) stay on.

---

## 5. Doing this on another laptop (step by step)

Written so you can follow it literally. Each step says what to check, and what to do if the check fails. **Keep a known-good EFI on a USB stick before you start.**

### Step 0: Does this even apply to you?

You're in the same situation if **all** of these are true:

- Your trackpad is an I2C HID device that storms (or is dead) with VoodooI2C in GPIO mode, and works in Windows.
- In the DSDT, the trackpad's `_CRS` can return either a `GpioInt` or an `Interrupt` (APIC) resource. Look for something like `If (TPDM == Zero) { Return (ConcatenateResTemplate (SBFB, SBFG)) } Return (ConcatenateResTemplate (SBFB, SBFI))`.
- The APIC interrupt number the BIOS uses is **≥ 48** (VoodooI2C logs or ioreg will show it falling back to GPIO because the pin is > 0x2F).

If the APIC number is < 48, you don't need any of this: stock VoodooI2C will use APIC mode by itself.

### Step 1: Find your pad and its registers

1. In the DSDT, find what pad the trackpad uses. On Dell it's `GPDI` in `_INI` (`INT1 = GNUM (GPDI)`, `INT2 = INUM (GPDI)`). The value is packed as `0xGGCCPPPP`-ish. On this laptop `GPDI = 0x04010003`, meaning group GPP_B, pad 3. Read your GNVS value from memory (UEFI shell `dmem`) or from the DSDT's `OperationRegion (GNVS ...)` default.
2. Work out the physical address of the pad's `PADCFG DW0`. For Cannon Lake-LP / Comet Lake-LP:
   - `SBREG_BAR` is usually `0xFD000000` (check `SBRG` in the DSDT).
   - Address = `SBREG_BAR + (community port ID << 16) + PADCFG offset + pad_index * 0x10`.
   - Port IDs (CNP-LP): community 0 = `0x6E` (GPP_A, GPP_B, …), community 1 = `0x6D`, community 4 = `0x6A` (GPP_C, …), community 5 = `0x69`.
   - PADCFG offset is `0x600` on CNP-LP. `pad_index` counts from the start of the community: GPP_A has 25 pads, so GPP_B3 = 25 + 3 = 28. 0x600 + 28 × 0x10 = **0x7C0**, giving `0xFD6E07C0`.
   - The pad tables are in VoodooGPIO, `CannonLake-LP/VoodooGPIOCannonLakeLP.hpp` (`cnllp_community*_gpps`). They give each group's first pad index (GPP_B = 25..50) and its GPIO number base (GPP_B starts at 32, so GPP_B3 is GPIO pin 35; GPP_C23 is 256 + 23 = 279).
   - The group's lock register is at `community base + 0x80 + group_number × 8` (GPP_B = group 1 → `0x88`). HOSTSW_OWN is at `0xB0 + group_number × 4`.
3. Boot a UEFI shell (OpenShell from OpenCore works) and read the registers **read-only**. Edit the addresses in [`diagnostics/padregs.nsh`](diagnostics/padregs.nsh) and run it; it writes `padregs.txt` next to it. Or by hand: `mm 0xFD6E07C0 -w 4 -MMIO -n`.
4. Decode DW0:
   - bit 20 must be 1 (routed to IOAPIC). If it's 0, this approach can't work.
   - bit 23 (RXINV) = 0 together with your line being active-low is the storm cause.
   - Check the group's `PADCFGLOCK` register (see above; bit n = pad n of that group). If your pad is **not** locked, you may not need this patch at all: let VoodooGPIO set RXINV and see if the storm stops.
5. DW1 bits 0–6 = INTSEL = the IOAPIC input it's wired to. It must be ≥ 48. The driver reads this itself; you just need to know it.

### Step 2: Find the IOAPIC

- Read the MADT (`APIC` table, disassemble it with `iasl`). Look for the I/O APIC entry: address (usually `0xFEC00000`) and GSI base (should be 0).
- Make sure there's no DMAR table / VT-d interrupt remapping active (the driver refuses remapped entries anyway).
- In BIOS setup, if there's an option like "IOAPIC 24-119 Entries", it must be **enabled**, otherwise input 51 doesn't exist.

### Step 3: Pick a spare IOAPIC input k (16–47)

Run [`diagnostics/check-apic-alias.sh`](diagnostics/check-apic-alias.sh) (section 3 of its output lists inputs macOS uses). Pick a number between 16 and 47 that:

- isn't in that list,
- isn't used by anything in Windows (Device Manager → View → Resources by type → IRQ),
- isn't hard-wired to some PCI INTx in the DSDT `_PRT` you might use later. Since every device here runs MSI, this was a non-issue; 40 was free.

### Step 4: Adapt and build the driver

1. Get the sources:
   ```bash
   git clone --recursive https://github.com/VoodooI2C/VoodooI2C.git
   cd VoodooI2C && git checkout v2.9.1 && git submodule update --init --recursive
   git clone https://github.com/acidanthera/MacKernelSDK.git
   ```
   (If submodule update complains "transport 'file' not allowed", use `git -c protocol.file.allow=always submodule update --init --recursive`.)
2. Apply the patch:
   ```bash
   cd "VoodooI2C Satellites/VoodooI2CHID"
   git apply /path/to/this/repo/apic-alias.patch
   cd ../..
   ```
3. Edit the constants at the bottom of `VoodooI2CHIDDevice.cpp`: `ALIAS_HID_NAME` (your trackpad's `_HID` **after** `_INI` ran, i.e. what ioreg shows as the device name), `ALIAS_IOAPIC_PHYS`, `ALIAS_PAD_DW0_PHYS`.
4. Build just the HID kext (needs full Xcode, not only the command line tools):
   ```bash
   xcodebuild -workspace VoodooI2C.xcworkspace -scheme VoodooI2CHID -configuration Release -derivedDataPath build
   ```
   Result: `build/Build/Products/Release/VoodooI2CHID.kext`. You don't need VoodooInput for this target.

### Step 5: Adapt the SSDT

Edit [`acpi/SSDT-TPD1-APICALIAS.dsl`](acpi/SSDT-TPD1-APICALIAS.dsl):

- Change the device path (`_SB.PCI0.I2C1.TPD1`) to yours.
- `SBFB` must be the name of your device's I2C resource template; check your DSDT.
- Put your spare input `k` in the `Interrupt (...) { k }` line. Keep it **Edge, ActiveHigh**: that's only what AppleAPIC programs into entry k, and the real line config is done by the driver on input 51.

Compile with `iasl SSDT-TPD1-APICALIAS.dsl` and put the `.aml` in `EFI/OC/ACPI`.

### Step 6: OpenCore config

1. Add the SSDT to `ACPI → Add`.
2. Add the `_CRS → XCRS` patch with the right `Base` (see the table in section 4). Before trusting it, check your DSDT: the first `_CRS` after the start of your trackpad's `_CRS` method should be the method name itself. In the `.aml` it looks like `14 xx 5F 43 52 53` (Method op, length, `_CRS`).
3. Replace `VoodooI2CHID.kext` in `EFI/OC/Kexts` with yours. Keep everything else from official VoodooI2C.
4. Remove `force-polling`, any "disable trackpad" SSDT or `_STA` patch, and any old custom VoodooGPIO.
5. Run `ocvalidate` matching your OpenCore version.

### Step 7: Reboot and verify

```bash
sh diagnostics/check-apic-alias.sh TPD1
```

You want:

- `"Interrupt Mode" = "APIC"`
- `"apic-alias" = Yes`, `apic-alias-src-gsi` = your k, `apic-alias-dst-gsi` = your INTSEL (51 here)
- `apic-alias-irqs` going up while you use the trackpad and staying flat when you don't

If `apic-alias` is missing, the driver decided not to enable it and logged why. Logs only show up with `sudo`:

```bash
sudo log show --last boot --predicate 'eventMessage CONTAINS "APIC alias"'
```

| Log says | Meaning / fix |
|---|---|
| `nub is not in APIC mode` | SSDT/patch didn't apply, or k > 47. Check `IOInterruptSpecifiers` on the device. |
| `unexpected source GSI` | k outside 16..47. |
| `sanity check failed (IOxAPIC route 0)` | Wrong `ALIAS_PAD_DW0_PHYS`, or this pad isn't routed to the IOAPIC. |
| `dst GSI` < 48 or > MRE | Wrong pad address, or the BIOS "IOAPIC 24-119" option is off. |
| `RTE k not usable` | Entry k wasn't programmed as expected (remapping on? some other device using k?). Pick another k. |
| `verify failed` | Something else is writing the IOAPIC. Shouldn't happen; report it. |

If the trackpad works but the system still feels choppy, compare `apic-alias-drain-reads` with `apic-alias-irqs`. A few drain reads per interrupt is normal while touching. Big numbers while idle mean the line is stuck low, so look at the trackpad's power/reset sequence.

### Step 8: Separate physical buttons (if your pad has them)

The button fixes are already in `apic-alias.patch` and need no constants. Test them:

1. No finger on the pad: one left click in a text field should put the cursor there, not select a word or paragraph.
2. No finger on the pad: a right click should open the menu and the menu should stay open.
3. Hold the left button, then drag with a finger: a normal selection rectangle on the desktop.
4. Double click still works (open a folder).
5. 2, 3 and 4 finger gestures still work.

If something is still off, measure before changing anything:

1. Apply [`diagnostics/button-debug/diag-rings.patch`](diagnostics/button-debug/diag-rings.patch) **on top of** `apic-alias.patch`, build, install, reboot. This adds two read-only ring buffers. The first holds the last 256 raw I2C reports, with timestamp and line level, read through ioreg on `VoodooI2CHIDDevice` as `diag-ring`. The second holds what happened to each of the last 1024 reports in the multitouch driver: forwarded, held for a multi-report frame, suppressed, or dropped by the typing filter. That one is `mtdiag-ring` on `VoodooI2CPrecisionTouchpadHIDEventDriver`.
2. Run `sudo bash diagnostics/button-debug/run2.sh`. It says each step out loud (touch, click, drag…), takes ioreg snapshots after each step, then reboots, so you don't have to fight a misbehaving pointer to restart.
3. Decode with `python3 decode.py dev-N.plist` (raw reports) and `python3 decode2.py mt-N.plist` (per-report fate and button state). Compare button changes in the raw reports against what was forwarded.
4. Remove the diagnostic patch afterwards. It exports a 16 KB property every 16 reports.

Report byte layout used by the decoders, for this pad: `len(2) id(1) flags(1: tip, confidence, contact id) X(2) Y(2) scantime(2) contactcount(1) buttons(1: bit0 = Button 2 = left, bit1 = Button 3 = right)`. Check yours against your report descriptor (`ReportDescriptor` in ioreg).

---

## Files in this repo

```
apic-alias.patch                  the whole driver change, against VoodooI2CHID a478fd6
VoodooI2CHID/                     patched VoodooI2CHID source (drop-in for VoodooI2C v2.9.1)
bin/VoodooI2CHID.kext             my build (Release, x86_64). Only for a Latitude 5310 with the same BIOS layout!
acpi/SSDT-TPD1-APICALIAS.dsl/.aml the SSDT
acpi/opencore-ssdts/              the other SSDTs this machine uses (EC, USBX, PLUG, PMC, AWAC, PNLF, HPET, USB reset)
acpi/oem-dell-latitude-5310/      original Dell ACPI tables (.aml) + disassembled DSDT/SSDTs (.dsl)
opencore/config.sanitized.plist   full OpenCore config, serials removed
opencore/config-snippet.plist     only the entries needed for this fix
diagnostics/padregs.nsh           UEFI shell script to dump the pad registers (read-only)
diagnostics/padregs-latitude5310.txt   my dump
diagnostics/check-apic-alias.sh   read-only macOS check script
diagnostics/button-debug/         diag-rings.patch (optional, read-only ring buffers), run2.sh (guided test + auto reboot), decode.py, decode2.py
```

## Other notes for this laptop

These aren't part of the trackpad fix, but cost me time and may save you some:

- **OpenCore 1.0.8 panics at boot** on this machine (`Unable to find driver for this platform: "ACPI"`, reproducible). The same config with the 1.0.7 binaries boots fine, so I'm staying on 1.0.7.
- **macOS 26.7 broke the backlight fix.** WhateverGreen's `enable-backlight-registers-alternative-fix` (`-igfxblt`) no longer applies on 26.7.x and the internal panel's backlight stayed off for minutes after boot. Switching to the older `enable-backlight-registers-fix` (`-igfxblr`) fixed it. See [acidanthera/bugtracker#2560](https://github.com/acidanthera/bugtracker/issues/2560).
- **No working sleep.** S3 resume is broken in the firmware (Setup var `0x14` = Sleep Mode, `0` = Force S3, `1` = OS Automatic/Modern Standby; with Force S3 even Windows can't wake). I left it at the default `1`.
- The boot-args `-igfxcdc` and `-igfxdvmt` are Ice Lake only and do nothing on this Comet Lake iGPU.

## Credits and license

- [VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) by Alexandre Daoud, CoolStar, and contributors. VoodooI2CHID is GPL-2.0, and so is this patch (see `LICENSE`).
- [OpenCore](https://github.com/acidanthera/OpenCorePkg), [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK), acidanthera.
- Debugging, the register dumps and the patch were done together with Claude (Anthropic's AI) over a few long sessions. A couple of design points (re-arming before reset, the drain cap, uncached mappings) came out of a review round with Gemini. For the button problem, Gemini also suggested which fields to record and confirmed the empty-report diagnosis; dropping `02 00` reports at the source was its suggestion.

No warranty. This pokes IOAPIC registers from a kext. It works here; on your machine, read section 5 first.
