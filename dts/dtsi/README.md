# Redmi 9A (`dandelion`) DTS Fragments

Device-tree fragments for Xiaomi Redmi 9A (`dandelion`, MT6765 / MT6762) targeting the
maintainer DTS layout in `meowchik69/linux-dandelion-mainline` (Linux 7.3.8,
`mt6762g-xiaomi-dandelion.dts`, `mt6762g-xiaomi-dandelion-android.dts`, `mt6765.dtsi`,
`mt6357.dtsi`).

Every fragment uses named labels from `mt6765.dtsi`, `mt6357.dtsi` and
`mt6762g-xiaomi-dandelion.dts` (`&mt6357_pmic`, `&pio`, `&i2c5`, `&dandelion_pack`,
`&auxadc`, `&thermal`, `&camsys`, `&mipi_csi0`, `&mipi_csi2`, `&seninf`, `&camsv1`).
Each fragment compiles standalone (tested with `dtc` against the maintainer DTS) and
they also compose cleanly together without order dependencies between fragments.

**Verification summary (`dtc` 1.7.2, maintainer DTS commit
`640f409f98a842e798df2a0488e35a1f0d2523d6`):** all 7 fragments were verified individually
and in combination against both `mt6762g-xiaomi-dandelion.dts` and
`mt6762g-xiaomi-dandelion-android.dts` via the kernel build's C preprocessor + `dtc`
command line (`cpp -x assembler-with-cpp -D__DTS__ ...` + `dtc -b 0 ...`), as well as through
kbuild explicit `.dtb` targets (`make ARCH=arm64 LLVM=1 -j4 mediatek/<name>.dtb`). In all
12 tested cases (2 baselines, `common` Linux/Android, `full` Linux/Android including the
charger fragment, and all 7 fragments individually) `dtc` returned `0`, with **0 new
warnings** under kbuild's warning flags and **0 new warnings** with all `-Wno-*` warning
suppressors removed (the only 2 warnings present in strict mode are pre-existing
`mt6765.dtsi` `simple_bus_reg` unit-address format warnings on `efuse@08000000` and
`interrupt-controller@0c000000`, identical in the unmodified baseline). Independent
maintainer-side/lead-side `cpp -x assembler-with-cpp` + `dtc` concatenation of all 7
fragments together also gave **`DTC_COMPILE_RC=0` and `warnings=0`**. Binary DTB node and
property diffs matched the intended changes only. Full matrix, exact per-case property
diffs, and reproduction commands are in `../docs/DTS-VERIFICATION.md`.

---

## Charger IC SKU warning — read before using the charger fragment

> **WARNING — CHARGER IC DIFFERS BY BATCH / RAM SKU**
>
> Redmi 9A was produced with **different charger ICs across batches/SKUs** — both
> **SGM41513 at 7-bit `0x1a`** and **TI BQ25601 at 7-bit `0x6b`** on `i2c5` exist:
>
> - **6 GB RAM MT6765 SKU** (our development/test unit, live-measured): **TI BQ25601**
>   at **`0x6b`** on `i2c5`. `0x6b` ACKed; `0x1a` did **not** respond (`-EREMOTEIO` / `-121`,
>   NACK), and stock 4.19 reported `part_no=2` (`BQ25601`).
> - **2 GB RAM MT6762G SKU** (maintainer `meowchik69`'s unit, per maintainer README):
>   **SGM41513** at **`0x1a`** on `i2c5`.
>
> `mt6765-6gb-bq25601-charger.dtsi` is **ONLY for a BQ25601 board** (verified on our 6 GB
> SKU). **Do NOT apply it on SGM41513 hardware.** Before merging or flashing, confirm
> which address ACKs on the target phone using a read-only **1-byte read** scan on `i2c5`:
>
> ```bash
> i2cdetect -y -r 5
> ```
>
> You must see **`0x6b`** and **not** `0x1a`. Use `-r` (1-byte read): MT6765 sets
> `I2C_AQ_NO_ZERO_LEN` in `i2c-mt65xx.c`, which masks `I2C_FUNC_SMBUS_QUICK`, so plain
> quick-mode `i2cdetect -y 5` fails with `-EOPNOTSUPP` (`-95`) on these adapters.
>
> **Node coexistence and preserving existing nodes:** this fragment adds its own child
> `bq25601_charger: charger@6b` (`reg = <0x6b>`) under `&i2c5`; it **does not** modify or
> overwrite any existing `charger` node (and maintainer's `mt6762g-xiaomi-dandelion.dts`
> at `640f409f9` currently has no charger child under `&i2c5` — only pinctrl, clocks,
> `use-push-pull`, and `clock-frequency = <100000>`, all of which are preserved).
> If you maintain an SGM41513 charger node (e.g. at `0x1a`) in a board branch or overlay,
> **keep that node in your tree** and enable **only the one charger node matching your
> board's physical IC**: omit/disable `charger@6b` on SGM41513 hardware, or disable the
> SGM41513 node (`status = "disabled"`) on a BQ25601 SKU. Stock 4.19 DT sources carry
> both `charger@6B` and `charger1@1A` templates for multi-SKU compatibility, which is why
> template presence in stock sources is not proof of the populated IC.

---

## Fragment overview

| File (`.dtsi`) | Hardware / function enabled | Kernel config symbols needed | Already in maintainer `dandelion-android.config` / `dandelion-linux.config`? | Kernel patch dependency (`patches/`) |
|---|---|---|---|---|
| `mt6765-dandelion-accdet.dtsi` | MT6357 ACCDET 3.5 mm headset jack detection (`pmic_accdet` child of `&mt6357_pmic`): input switch (`SW_HEADPHONE_INSERT`, `SW_MICROPHONE_INSERT`) and extcon (`HEADPHONE`, `MICROPHONE`), PMIC EINT0. | `CONFIG_EXTCON_MT6357` (`=y` or `=m`), `CONFIG_EXTCON` (`=y`), `CONFIG_INPUT` (`=y`), MFD `CONFIG_MFD_MT6397` | `CONFIG_EXTCON=y`, `CONFIG_INPUT=y` already set; **`CONFIG_EXTCON_MT6357` comes from patch `0003` and must be enabled** | `patches/0003-mt6357-accdet-extcon.patch` (adds driver, Kconfig/Makefile entry, and `mt6357-accdet` MFD cell + IRQ resources in `mt6397-core.c`) |
| `mt6765-dandelion-sy7803-flashlight.dtsi` | SY7803 GPIO torch and strobe flashlight (`/flash-sy7803`): `/sys/class/leds/sy7803:torch` and `/sys/class/leds/sy7803:flash` (GPIO 150 torch/`hwce`, GPIO 151 flash/`hwen`). | `CONFIG_LEDS_SY7803_GPIO` (`=y` or `=m`), `CONFIG_LEDS_CLASS=y`, `CONFIG_LEDS_CLASS_FLASH=y`, `CONFIG_GPIOLIB=y` | `CONFIG_LEDS_CLASS=y`, `CONFIG_LEDS_CLASS_FLASH=y` already set; **`CONFIG_LEDS_SY7803_GPIO` comes from patch `0004` and must be enabled** (keep `# CONFIG_LEDS_SY7802 is not set` — SY7802 is an I2C chip) | `patches/0004-leds-sy7803-gpio-flashlight.patch` |
| `mt6765-dandelion-powerkey-8s-reset.dtsi` | PMIC hardware long-press reset on power key only: 8 s hold (`TOP_RST_MISC[13:12] = 0`, `PWRKEY_RST_EN=1`, `HOMEKEY_RST_EN=0`). Merges into existing `keys` node; `key-power`/`key-home` unchanged. | `CONFIG_KEYBOARD_MTK_PMIC=y` | Already `=y` in both configs | None (uses upstream `drivers/input/keyboard/mtk-pmic-keys.c`) |
| `mt6765-6gb-bq25601-charger.dtsi` | **6 GB SKU only**: TI BQ25601 charger on `i2c5` (`charger@6b`, `"ti,bq25601"`, `0x6b`), VINDPM 4.2 V, IINDPM 0.5 A, WDT disabled, `ti,no-battery-psy`; plus charge profile limits on `dandelion_pack` (`simple-battery`). | `CONFIG_CHARGER_BQ256XX=y` (or `=m`), `CONFIG_I2C=y`, `CONFIG_I2C_MT65XX=y`, `CONFIG_POWER_SUPPLY=y`, `CONFIG_BATTERY_MT6357=y` (gauge) | `CONFIG_I2C=y`, `CONFIG_I2C_MT65XX=y`, `CONFIG_BATTERY_MT6357=y`, `CONFIG_POWER_SUPPLY=y` already set; **`# CONFIG_CHARGER_BQ256XX is not set` in maintainer configs — must enable `CONFIG_CHARGER_BQ256XX`** | `patches/0005-bq256xx-fix-health-init-and-cv.patch` (required for `ti,no-battery-psy` and correct 4.4 V CV / current init and HEALTH fix); `patches/0007-mt6357-gauge-not-charging-and-charge-full.patch` recommended for status/`charge_full` accuracy |
| `mt6765-dandelion-i2c-sensors-buses.dtsi` | Enables SoC I2C buses `i2c0` (GPIO83/82), `i2c1` (GPIO84/81), `i2c3` (GPIO50/51) with pinmux groups and 100 kHz open-drain timing, plus SoC `&auxadc` (`auxadc@11001000`). Zero unconfirmed sensor child nodes. | `CONFIG_I2C=y`, `CONFIG_I2C_MT65XX=y`, `CONFIG_I2C_CHARDEV=y` (for `/dev/i2c-*`), `CONFIG_MEDIATEK_MT6577_AUXADC=y` | All already `=y` in both maintainer configs (IIO sensor drivers themselves are separate per-chip choices) | None for buses/AUXADC (mainline `i2c-mt65xx.c`, `mt6577_auxadc.c`) |
| `mt6765-dandelion-thermal-auxadc.dtsi` | Explicitly enables `&thermal` (`thermal-sensor@1100b000`, `auxadc_thermal.c`) and `&auxadc` (SoC thermal zones + SoC AUXADC). Calibration caveats below and in docs. | `CONFIG_MTK_THERMAL=y`, `CONFIG_THERMAL_OF=y`, `CONFIG_MEDIATEK_MT6577_AUXADC=y`, `CONFIG_NVMEM_MTK_EFUSE=y` (plus `CONFIG_NVMEM_MTK_DEVINFO=y` if using LK ATAG calibration) | All already `=y` in both maintainer configs | None for enabling the driver; calibration data availability depends on boot-chain ATAG forwarding (see below) |
| `mt6765-dandelion-camera-stack.dtsi` | Base V4L2 camera plumbing only: `&camsys`, `&mipi_csi0`, `&mipi_csi2`, `&seninf`, `&camsv1` set `status = "okay"`. Creates `/dev/media*`, `/dev/video*` (`mtk-camsv-isp`) and `v4l-subdev` nodes with no sensor attached. | `CONFIG_MEDIA_SUPPORT=y`, `CONFIG_MEDIA_CONTROLLER=y`, `CONFIG_VIDEO_V4L2_SUBDEV_API=y`, `CONFIG_V4L2_FWNODE=y`, `CONFIG_COMMON_CLK_MT6765_CAMSYS=y`, `CONFIG_PHY_MTK_MIPI_CSI_0_5=y`, `CONFIG_MTK_SENINF30=y`, `CONFIG_MTK_CAMSV=y` | All already `=y` in both maintainer configs (note `dandelion_defconfig` alone lacks `PHY_MTK_MIPI_CSI_0_5`, maintainer's configs have it) | None for base stack. Phase-2 sensors/lenses require `patches/0008-media-i2c-dandelion-cameras-and-lenses.patch` and their `CONFIG_VIDEO_*` symbols |

### Related kernel patches that do not need a new `.dtsi` here

- `patches/0006-rtc-mt6357-year-epoch.patch`: fixes MT6357 RTC 1968 vs 1900 year epoch and
  range (1970–2095) only when both `of_machine_is_compatible("xiaomi,dandelion")` and
  `compatible = "mediatek,mt6357-rtc"` match. The `rtc` child node already exists in
  `mt6357.dtsi` (`CONFIG_RTC_DRV_MT6397=y` already in maintainer configs), so no DT
  change is needed.
- `patches/0007-mt6357-gauge-not-charging-and-charge-full.patch`: improves
  `mt6357-gauge.c` generic OCV status reporting (`NOT_CHARGING` when VBUS is present but
  `ibat < -30 mA`) and exposes `POWER_SUPPLY_PROP_CHARGE_FULL`. Uses the existing
  `dandelion_battery: gauge` node in maintainer's `mt6762g-xiaomi-dandelion.dts`
  (`CONFIG_BATTERY_MT6357=y` already set). Also benefits from `charge-full-design-microamp-hours`
  already present on `dandelion_pack` (5,000,000 µAh).

---

## How to apply (`#include`)

1. Copy the desired `.dtsi` file(s) into `arch/arm64/boot/dts/mediatek/` in the kernel tree
   (alongside `mt6762g-xiaomi-dandelion.dts`).
2. Add `#include` lines **at the end of `arch/arm64/boot/dts/mediatek/mt6762g-xiaomi-dandelion.dts`**
   (after all existing root-node blocks and `&label { ... };` overrides):

   ```dts
   /* At the very end of mt6762g-xiaomi-dandelion.dts */
   #include "mt6765-dandelion-accdet.dtsi"
   #include "mt6765-dandelion-sy7803-flashlight.dtsi"
   #include "mt6765-dandelion-powerkey-8s-reset.dtsi"
   #include "mt6765-dandelion-i2c-sensors-buses.dtsi"
   #include "mt6765-dandelion-thermal-auxadc.dtsi"
   #include "mt6765-dandelion-camera-stack.dtsi"
   /* 6 GB BQ25601 SKU ONLY — omit on 2 GB SGM41513 hardware: */
   #include "mt6765-6gb-bq25601-charger.dtsi"
   ```

   Why the end of `mt6762g-xiaomi-dandelion.dts` rather than right after
   `#include "mt6357.dtsi"`:
   - All `&label` references must appear after their label definitions in preprocessor
     order. `mt6765.dtsi` and `mt6357.dtsi` labels (`&pio`, `&mt6357_pmic`, `&seninf`, ...)
     are defined near the top of `mt6762g-xiaomi-dandelion.dts`, **but `dandelion_pack`
     is defined later inside `/ { dandelion_pack: battery { ... }; }` in
     `mt6762g-xiaomi-dandelion.dts` itself** (around line 132). Placing includes at the end
     guarantees every label used by every fragment is already defined, and that fragment
     overrides land on top of the board's own `&i2c5` block.
   - `mt6762g-xiaomi-dandelion-android.dts` simply does
     `#include "mt6762g-xiaomi-dandelion.dts"` and then overrides `chosen/bootargs`,
     `framebuffer@7ec50000`, and Android `fstab`. Therefore fragments included at the end
     of `mt6762g-xiaomi-dandelion.dts` apply to **both** the Linux and Android DTBs without
     modifying `mt6762g-xiaomi-dandelion-android.dts`.
   - Do **not** edit `arch/arm64/boot/dts/mediatek/Makefile` unless you want a separate
     DTB build target; normal `#include` into `mt6762g-xiaomi-dandelion.dts` builds both
     existing DTB targets unchanged.

3. Enable the required `CONFIG_*` options listed in the table above (using `scripts/config`
   or `merge_config.sh`, then `make olddefconfig`) and apply the referenced kernel patches
   with `git apply -p1 <patch>` (patches `0003`–`0008` are independent of the base DTS files
   and touch disjoint driver files, except none overlap each other).

4. Build the DTBs (or full kernel) with your normal build flow, e.g.:

   ```bash
   make ARCH=arm64 LLVM=1 -j4 mediatek/mt6762g-xiaomi-dandelion.dtb mediatek/mt6762g-xiaomi-dandelion-android.dtb
   ```

---

## Notes, interactions, and cautions

- **Combine freely.** `mt6765-dandelion-i2c-sensors-buses.dtsi` and
  `mt6765-dandelion-thermal-auxadc.dtsi` both set `&auxadc { status = "okay"; };`; `dtc`
  merges repeated property assignments to the same value cleanly with no duplicate
  properties or warnings.
- **Power-key 8 s reset is an immediate hardware reset.** Holding the power key for 8 s
  resets the SoC/PMIC immediately without Android/Linux shutdown, exactly like stock 4.19.
  `power-off-time-sec = <0>` is the register encoding index (`0` = 8 s, `1` = 11 s,
  `2` = 14 s, `3` = 5 s), not a literal seconds integer in a generic enum; `mtk-pmic-keys.c`
  shifts it into `TOP_RST_MISC[13:12]`.
- **Never add `power-supplies` to the PMIC `gauge` node.** `mt6357_gauge_init_status()` looks
  up `power-supplies` with `of_find_device_by_node()` (platform bus only). An I2C charger
  never resolves there, so the gauge defers forever and `mt6357-battery` vanishes. The
  charger links to the battery profile via `monitored-battery = <&dandelion_pack>` only.
- **SoC thermal calibration (`~16 °C` symptom).** `mt6765-dandelion-thermal-auxadc.dtsi`
  intentionally changes only `status` (it does not rewire `nvmem-cells`). On maintainer's
  U-Boot/uniLoader chain, SoC thermal zones may read ~16 °C with `"Device not calibrated,
  using default calibration values"` until LK `atag,devinfo` calibration words
  (`data[100..102]`, byte offset `0x190` inside the `data[]` array) are provided to Linux.
  See `../../docs/DTS-PARITY-OVERVIEW.md` for the exact nvmem cell wiring and
  ATAG forwarding requirements.
- **Camera sensor endpoints belong in Phase 2.** Do not add `port`/`endpoint` links on
  `seninf` `port@0..3` until `cam_id_probe` (in `tools/camera-id-probe/`) has confirmed which
  sensor model is actually populated on that slot and its driver is present to bind.
  Adding endpoints on `seninf` `port@1` or `port@3` will break `seninf` probe outright because
  `seninf` `phy-names` only provides `"csi0"` and `"csi2"` (for `port@0` and `port@2`).
  Adding an endpoint whose sensor driver fails probe also blocks `seninf`'s async notifier
  from completing, which prevents `/dev/video*` and `/dev/v4l-subdev*` registration.
- **Camera `iommus`.** `mt6765-dandelion-camera-stack.dtsi` keeps upstream
  `camsv1` `iommus` (works with m4u on U-Boot; on LK chains that inject `swiotlb=force` and
  break m4u, `camsv` falls back to 32-bit DMA after deferred-probe timeout). To skip m4u
  deferral entirely on `swiotlb=force` setups, uncomment or add
  `/delete-property/ iommus;` inside `&camsv1` as shown in the fragment comments.
- **Adapter numbering for I2C tools.** `mt6765.dtsi` defines `i2c0`..`i2c6` in `aliases`
  (and maintainer's board `aliases` block adds `mmc0`, `mmc1`, `serial0`, which merge with
  them). Enabled buses therefore map to their hardware bus index (`i2c0` -> `/dev/i2c-0`,
  `i2c1` -> `/dev/i2c-1`, `i2c3` -> `/dev/i2c-3`, `i2c5` -> `/dev/i2c-5`). Always confirm
  via each adapter's `of_node` under `/sys/class/i2c-adapter/` before running tools. Also,
  MT6765 masks `I2C_FUNC_SMBUS_QUICK` (`I2C_AQ_NO_ZERO_LEN` quirk, `-EOPNOTSUPP`), so use
  `i2cdetect -y -r N` (1-byte read) rather than default quick mode.
