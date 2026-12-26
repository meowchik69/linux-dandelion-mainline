# Read-Only Camera Sensor Chip ID Probe (`cam_id_probe`)

Kernel module (`cam_id_probe.ko`, `compatible = "t210,cam-power-probe"`) plus runner script (`run_cam_probe.sh`) that powers Redmi 9A (`dandelion`, MT6765) camera sensor slots **one at a time** using stock 4.19 power/reset/MCLK sequences and performs **strictly read-only I2C chip-ID reads** to identify which physical sensors are populated on a given board.

**Module build status**: builds cleanly on Linux **7.3.8** (0 errors, 0 warnings, with default kernel flags; `cam_id_probe` module builds on 7.3.8, MODPOST/BTF clean, `GPL` license, no external module symbol dependencies).  
**Live hardware ID results on this deliverable**: pending (see [Live test results](#live-test-results)).

## Files

- `cam_id_probe.c` — platform driver source (`GPL-2.0`, SPDX tagged).
- `Makefile` — standalone `M=` external module Makefile (`obj-m += cam_id_probe.o`).
- `run_cam_probe.sh` — on-device POSIX `/bin/sh` runner script (root, refuses to run if sensor drivers are loaded, captures `/proc/t210_cam_probe` to a file, unloads module cleanly).

## Build the module for 7.3.8

You must build against a configured kernel build tree matching the **exact running kernel** (`KERNELRELEASE`, `CONFIG_MODVERSIONS` / `LOCKDEP` / structure layouts, compiler flags, and `Module.symvers`). Do not load a `.ko` built against a different kernel build.

Out-of-tree module build (in WSL or Linux host with `clang`/`llvm` toolchain; `-j4` recommended):

```sh
export KERNEL_SRC=/path/to/kernel-src          # kernel source tree (read-only use)
export KBUILD_OUT=/path/to/kernel-build-out    # matching O= build output containing .config & Module.symvers

make -C "$KERNEL_SRC" O="$KBUILD_OUT" M="$PWD" ARCH=arm64 LLVM=1 -j4 modules
# If building in-tree (no O=):
# make -C "$KERNEL_SRC" M="$PWD" ARCH=arm64 LLVM=1 -j4 modules
```

Produces `cam_id_probe.ko`. Verify `vermagic` matches the target (`modinfo -F vermagic cam_id_probe.ko`, expected `7.3.8... SMP preempt mod_unload aarch64` matching the running kernel's exact release string).

Push `cam_id_probe.ko` and `run_cam_probe.sh` to the device with `adb push` (never transfer binaries via `adb shell cat`) into a directory on device such as `/data/local/tmp/cam-probe/`.

## Expected chip IDs (4.19-verified) and I2C buses

Bus mapping on MT6765 dandelion:
- **`i2c-2`** (adapter number 2, base `0x11009000`): main camera (`MAIN`), macro camera (`MACRO`), and AF voice-coil motor (`AF`).
- **`i2c-4`** (adapter number 4, base `0x11011000`): sub/front camera (`SUB`) and depth camera (`DEPTH`).

All addresses below are **7-bit I2C slave addresses** (not 8-bit write/read byte addresses — shift left by 1 mentally when comparing 8-bit datasheets):

| Slot (`slots=` name) | Candidate sensor | 7-bit I2C address (adapter) | ID register(s) & address width | Expected chip ID | Notes |
|---|---|---|---|---|---|
| `main` | **HI1337** (Hynix) | `0x20` (`i2c-2`) | `0x0716` and `0x0717` (**16-bit** big-endian register address pointer, 1 byte read each) | **`0x1337`** | ID read from default state; 16-bit register address pointer is standard for HI1337 |
| `sub` | **GC5035** (GalaxyCore) | `0x3f` (`i2c-4`) | `0xf0` and `0xf1` (8-bit register address, 1 byte each) | **`0x5035`** | Read on default page 0 after reset; **no `0xfe` page-switch write** |
| `macro` | **HI259** (Hynix) | `0x30` (`i2c-2`) | `0x04` (8-bit register address, 1 byte) | **`0xe1`** (`raw_id=0x00e1`) | Two 4.19 power sequences tested in separate passes: `HI259_I` and `HI259_III` (GPIO 109 acts PWDN-like, different polarity timing) |
| `depth` | **OV02B** (OmniVision) | `0x3c` (`i2c-4`) | `0x02` and `0x03` (8-bit register address, 1 byte each) | **`0x002b`** | Probe reads **default page 0 only and never writes page register `0xfd`**. (Official driver sets `0xfd = 0` explicitly to select page 0; since reset defaults to page 0, the probe avoids all page/data writes.) |
| `depth` | **GC02M1** (GalaxyCore, alternative depth part) | `0x37` **and** `0x10` (`i2c-4`, both probed) | `0xf0` and `0xf1` (8-bit register address, 1 byte each) | **`0x02e0`** | Separate pass using `GC02M1_II` power/reset sequence; both candidate 7-bit addresses `0x37` then `0x10` are read for `0xf0/0xf1` |

Additional purely diagnostic reads reported per slot (never data/page/OTP writes):
- `main` also reads 2-byte-address EEPROM vendor marker offsets (`0x54` regs `0x0001` & `0x0010`, `0x58` reg `0x0001`; `0x02` = Truly vendor marker, distinguishing `_I`/`_III` vs `_II` module variants) and performs a pure `I2C_M_RD` ACK check on AF VCM address **`0x0c`** on `i2c-2` with `vldo28` briefly enabled (both while MAIN is powered and in standalone `af` slot).
- `sub` also reads EEPROM `0x51` offset `0x0001`.
- `macro` also reads EEPROM `0x50` offsets `0x0001` (`_I`/`_II`) and `0x0010` (`_III`).

### GPIO, MCLK, and pinctrl mapping used by `/cam-power-probe` DT node

- `clocks` / `clock-names` `mclk0`..`mclk3` (24 MHz requested):
  - `mclk0`: `CAMTG0` / `CMMCLK0` (GPIO 99) — used by `main`
  - `mclk1`: `CMMCLK1` (GPIO 100) — used by `sub`
  - `mclk2`: `CMMCLK2` (GPIO 108) — used by `macro`
  - `mclk3`: `CMMCLK3` (GPIO 88) — used by `depth` (OV02B and GC02M1 both use cam3 MCLK/RST)
- `reset-gpios` (4 entries in slot order, DT flag `0` = physical polarity):
  - `[0]` GPIO 101 (`cam0` RST) — `main`
  - `[1]` GPIO 102 (`cam1` RST) — `sub`
  - `[2]` GPIO 109 (`cam2` RST / PWDN) — `macro`
  - `[3]` GPIO 87 (`cam3` RST) — `depth`
- Optional `pinctrl` 8 states `"mclk0-on"`, `"mclk0-off"`, ..., `"mclk3-on"`, `"mclk3-off"` (applied around clock enable/disable when present).
- Stock per-step `pin_on_delay` delays (in ms, `1`/`2`/`3`/`5` ms per sequence step), plus stock trailing `5 ms` (and extra settle margin), then stock reverse-order power-off (`delay` then physical-low reset) and a **10 ms** settle delay between passes. I2C reads run at bus speed (kernel `i2c2`/`i2c4` typically 400 kHz on probe DT).

## LDO power rails and safety rules

| DT supply property | Rail name in code | Voltage set by probe | Purpose / per-sensor voltage |
|---|---|---|---|
| `vcama-supply` | `vcama` | **2.8 V** (`2800000` uV) | AVDD analog supply (HI1337, GC5035, HI259, OV02B, GC02M1 all use 2.8 V AVDD) |
| `vcamd-supply` | `vcamd` | **1.1 V** (`1100000` uV) for HI1337 `main`; **1.2 V** (`1200000` uV) for GC5035 `sub` | DVDD digital core supply (note 1.1 V vs 1.2 V differs per sensor! `HI259` and depth sequences omit DVDD per 4.19 tables) |
| `vcamio-supply` | `vcamio` | **1.8 V** (`1800000` uV) | DOVDD I/O supply |
| `vldo28-supply` | `vldo28` | **2.8 V** (`2800000` uV) | AF VCM supply (optional DT supply — `devm_regulator_get_optional`; probed only for AF `0x0c` ACK check or `af` slot) |

Mandatory safety invariants implemented in `cam_id_probe.c`:
1. **Voltage set before enable**: for a disabled rail, `regulator_set_voltage(r, uv, uv)` is always called **before** `regulator_enable(r)`.
2. **Never change voltage on an externally enabled rail**: if `regulator_is_enabled(r)` is already true (e.g. another driver enabled it), the probe reads `regulator_get_voltage(r)` and proceeds **only if** the current voltage is within **50 mV** (`50000` uV) of the target; if it differs by **> 50 mV** it logs a warning and **skips with `-EBUSY`** rather than changing voltage under a live load. When enabled externally within tolerance, its `regulator_enable` reference is balanced by `regulator_disable` on cleanup.
3. **Required vs optional supplies**: `vcama`, `vcamd`, `vcamio` and `vldo28` lookups — `vcama`/`vcamd`/`vcamio` are required (`devm_regulator_get` fails probe with `dev_err_probe` if missing so we never probe with an unknown supply), `vldo28` is optional (skipped gracefully if absent).
4. **One slot at a time, reverse-order undo + unconditional sweep**: every pass records an applied-step stack (`applied[]`, max 16 steps) and on completion or failure unwinds steps in **reverse order** with stock delays (`mdelay(pin_on_delay)` then physical-low state off). After every pass, `cleanup_all_power()` unconditionally drives **all 4 reset GPIOs low**, disables **all 4 MCLKs**, and disables owned LDOs (`vldo28`, `vcamd`, `vcamio`, `vcama`), then waits 10 ms. Both `remove()` and module unload run `cleanup_all_power()` so `rmmod` always returns rails to off.
5. **Read-only I2C transactions only**:
   - Sensor ID reads use `i2c_transfer` with two messages: write of **only** register-address pointer bytes (2-byte big-endian for 16-bit-address sensors; 1-byte for 8-bit-address sensors) followed by repeated-start `I2C_M_RD` (up to 3 retries on transient failure).
   - AF `0x0c` check is a pure 1-byte `I2C_M_RD` with **zero write bytes**.
   - **Never** writes sensor page registers (`0xfd` / `0xfe`), OTP enable registers, streaming control, gain, or shutter registers.

### Why a naive `i2c` bus scan finds 0 ACKs

If you boot a normal DT where camera regulators are off (or run `i2cdetect -y -r 2` / `i2cdetect -y -r 4` without powering sensors first), a scan typically reports **zero ACKs** on every address — even when all sensors are physically soldered and working:

- **Unpowered silicon cannot ACK I2C**: I2C slaves use open-drain pull-downs and digital state machines powered by their IO/core rails (`vcamio` 1.8 V, `vcama` 2.8 V, `vcamd` 1.1/1.2 V; `vldo28` for AF). With LDOs disabled and reset held at its inactive/off level, the I2C receiver/transmitter inside the sensor is unpowered. It cannot pull SDA low to acknowledge its address — SDA stays pulled high by the bus pull-up resistors and every transaction NACKs.
- **Reset & clock prerequisites**: even with LDOs on, some sensors will not ACK until `RESET` is released to its active polarity after the required delay and (on many designs) 24 MHz `MCLK` is running so internal PLLs/sensor timing initialize.

Therefore a cold `i2cdetect` ACK scan on unpowered camera buses proves nothing about sensor presence. Powering each slot with its exact stock LDO voltages/order, MCLK, and reset sequence first — which `cam_id_probe` does in isolation — is required to get meaningful ACKs and chip IDs.

## DTB requirements (stage-1 probe DT vs. stage-2 sensor DT)

Use a **matching stage-1 camera-probe DTB** built from your working kernel's DTS base for phase 1:
- Must contain root child node `/cam-power-probe` with `compatible = "t210,cam-power-probe"`, `vcama-supply`, `vcamd-supply`, `vcamio-supply` (and optionally `vldo28-supply`), `clocks` + `clock-names` `"mclk0"`..`"mclk3"`, `reset-gpios` (4 entries with flag `0` physical polarity), and optionally `pinctrl-names` / `pinctrl-0..7` (`mclk0-on`..`mclk3-off`).
- Must have the camera I2C controllers enabled and muxed with correct pins (`i2c2` at `0x11009000` -> Linux `i2c-2`, `i2c4` at `0x11011000` -> Linux `i2c-4` — verify adapter numbers with `/sys/bus/i2c/devices/i2c-*/of_node` if your base DT enables other adapters earlier). If `adap2` or `adap4` is missing, corresponding slots print `SKIP no_i2c2_adapter` / `SKIP no_i2c4_adapter`.
- Must NOT enable V4L2 sensor subdevice nodes that would drive the same rails/reset lines concurrently, and sensor `.ko` drivers must not be loaded (`run_cam_probe.sh` checks `/proc/modules` for `hi1337`, `gc5035`, `hi259`, `ov02b`, `gc02m1` and refuses to run if any is present).

Boot with that DTB via your normal kernel DTB replacement / boot image flow (keep the kernel Image and DTB matched — never mix a DTB from an incompatible kernel or layout without verifying reserved-memory/phandle consistency).

## Two-phase workflow (Phase 1 ID probe -> Phase 2 sensor driver + matching DT)

1. **Phase 1 — Identify what is physically on each slot**:
   - Boot the stage-1 `/cam-power-probe` DTB (probe DT only; sensor drivers **not** loaded).
   - Push `cam_id_probe.ko` and `run_cam_probe.sh`, then run on device root shell:
     ```sh
     MOD_DIR=/data/local/tmp/cam-probe sh /data/local/tmp/cam-probe/run_cam_probe.sh
     # Or probe only specific slots:
     MOD_DIR=/data/local/tmp/cam-probe SLOTS=main,sub sh /data/local/tmp/cam-probe/run_cam_probe.sh
     ```
   - Inspect `match=... MATCH=yes` lines (and raw register hex values `regXXXX=0x..` / `ERR(...)` codes if `MATCH=no`). Confirm macro `HI259` variant and depth `OV02B` vs `GC02M1` (and `GC02M1` address `0x37` vs `0x10`) and EEPROM vendor markers from real reads.
2. **Phase 2 — Use matching sensor DT + specific sensor driver `.ko`**:
   - Only after Phase 1 confirms which chip model actually answers on each slot, boot/build a **phase-2 sensor DT** where each confirmed sensor node has that model's `compatible` (`"hynix,hi1337"`, `"galaxy,gc5035"`, `"hynix,hi259"`, `"ovti,ov02b"`, `"galaxy,gc02m1"`), `reg` = confirmed 7-bit address, correct `mclk`/`reset-gpios`/supplies, and load the matching sensor `.ko` driver (`hi1337.ko`, `gc5035.ko`, `hi259.ko`, `ov02b.ko`, or `gc02m1.ko`). Do **not** leave `/cam-power-probe` active alongside sensor drivers — phase 2 uses real sensor nodes and drivers, not the power-probe node.
   - **`seninf` endpoint port restriction (`port@0` or `port@2` ONLY)**: on this platform's `seninf` device tree, `phy-names` contains **only `"csi0"` and `"csi2"`** (`phy-names = "csi0", "csi2"`). In the CSI2/MIPI driver `phy-names` maps `port@0` -> `"csi0"` and `port@2` -> `"csi2"`. Therefore you **may only connect sensor endpoints to `seninf` `port@0` or `port@2`** (and their corresponding remote endpoints bidirectionally). Connecting an endpoint on `port@1` or `port@3` makes `seninf` request `"csi1"` or `"csi0b"`, which do not exist in `phy-names` / `phys`, causing `seninf` probe to fail or hang. (If you truly needed another CSI port, you would have to add matching `phy-names` and `phys` entries first — not done here.)
   - Physical lane routing note: main HI1337 is typically on CSI0 (`port@0`, 4-lane `mipi-csi0`) and sub/macro/depth on CSI2 (`port@2`), but physical CSI port assignment is a board-routing inference until verified by actual frame capture — if chip ID and sensor stream registers work yet `camsv` receives no frames, swap `port@0` and `port@2` in phase-2 DT. With only one sensor endpoint attached, `seninf` default routing maps it to source pad 4 (`port@4` -> `camsv` -> `/dev/video0`); with multiple sensors attached simultaneously, only sink 0 maps to `camsv` by default unless `VIDIOC_SUBDEV_S_ROUTING` is issued on `seninf`. Also ensure every sensor referenced by phase-2 DT endpoints has its driver `.ko` loadable and matching hardware — if a sensor driver probe fails (`-ENODEV`), `seninf`'s async subdevice list stays waiting and `/dev/v4l-subdev*` nodes are not registered.

### Output format of `cam_id_probe`

Module logs every report line to dmesg prefixed `CAMPROBE ` and accumulates them in read-only `/proc/t210_cam_probe` (created by the module; `/proc/t210_cam_probe` is the driver's fixed procfs filename). Typical lines:

```text
BEGIN read-only camera ID probe (one slot at a time, pointer-only reads)
slot=MAIN addr=0x20 reg0716=0x13 reg0717=0x37 raw_id=0x1337 expect=0x1337 match=hi1337 MATCH=yes
slot=MAIN eeprom_vendor_raw ee54_0001=0x02 ee54_0010=... ee58_0001=... (0x02=Truly; 0x54=_I/_III eeprom, 0x58=_II eeprom)
slot=MAIN af=0x0c vldo28_with_main ack=ACK (ret=0)
...
END all camera LDOs/MCLKs off, RST pins low
```

`run_cam_probe.sh` saves the report to `$OUT_DIR/cam_probe_${SLOTS}.txt` (default `$MOD_DIR/cam_probe_all.txt`), unloads `cam_id_probe` cleanly (`rmmod` without `-f`), and prints `CAMPROBE` lines from dmesg.

## Live test results

Pending — lead updates after hardware run.
