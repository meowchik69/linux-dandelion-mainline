# Redmi 9A (`dandelion`) DTS Parity Fragments & Power/Thermal/Camera/Peripheral Notes

This document accompanies the device-tree fragments in `dts/dtsi/` and companion technical documentation for
Xiaomi Redmi 9A (`dandelion`, MT6765 / MT6762) targeting `meowchik69/linux-dandelion-mainline`
(Linux 7.3.8). They extend the maintainer's existing board DTS
(`arch/arm64/boot/dts/mediatek/mt6762g-xiaomi-dandelion.dts`, inherited by
`mt6762g-xiaomi-dandelion-android.dts`) and are designed to work alongside kernel patches
`patches/0003` through `patches/0008` in this pull request.

## Contents

### `dts/` — Device-tree fragments and usage guide

| Fragment | Purpose |
|---|---|
| `dts/mt6765-dandelion-accdet.dtsi` | MT6357 ACCDET 3.5 mm headset jack detection (`pmic_accdet` under `&mt6357_pmic`; input switch + extcon + PMIC EINT0). Needs patch `0003` and `CONFIG_EXTCON_MT6357`. |
| `dts/mt6765-dandelion-sy7803-flashlight.dtsi` | SY7803 GPIO flashlight (`/flash-sy7803`: `sy7803:torch` on GPIO 150, `sy7803:flash` on GPIO 151 with hard timeout). Needs patch `0004` and `CONFIG_LEDS_SY7803_GPIO`. |
| `dts/mt6765-dandelion-powerkey-8s-reset.dtsi` | MT6357 PMIC power-key 8 s hardware reset (`LP_ONEKEY` mode, power key only, `TOP_RST_MISC[13:12]=0`). Uses upstream `mtk-pmic-keys.c`, no kernel patch needed. |
| `dts/mt6765-6gb-bq25601-charger.dtsi` | **6 GB MT6765 SKU only (BQ25601 @ `0x6b` on `i2c5`)** charger node and `simple-battery` charge limits. **Do not use on SGM41513 (`0x1a`) boards.** Needs `CONFIG_CHARGER_BQ256XX` and patch `0005` (patch `0007` recommended). |
| `dts/mt6765-dandelion-i2c-sensors-buses.dtsi` | Enables SoC I2C `i2c0`, `i2c1`, `i2c3` (with pinctrl pinmux on `&pio`, 100 kHz) and `&auxadc` for Phase-1 sensor bring-up, without unverified sensor child nodes. |
| `dts/mt6765-dandelion-thermal-auxadc.dtsi` | Enables SoC `&thermal` and `&auxadc` (mainline `auxadc_thermal` + `mt6577_auxadc`). Explains SoC `~16 °C` uncalibrated behavior and `atag,devinfo` nvmem calibration wiring. |
| `dts/mt6765-dandelion-camera-stack.dtsi` | Enables base camera framework only (`&camsys`, `&mipi_csi0`, `&mipi_csi2`, `&seninf`, `&camsv1`) so `/dev/media*` / `/dev/video*` register for `QUERYCAP` without pre-declaring unverified sensors. |

See **`dts/README.md`** for the fragment-to-config/patch dependency table, exact `#include`
placement instructions, combination compatibility, and `dtc` verification summary.

### `docs/` — Technical documentation

- `docs/DTS-POWER-THERMAL-CAMERA-PERIPHERALS.md`: detailed power/charger/gauge model,
  PMIC keys 8 s hardware reset mechanics and risks, SoC thermal `atag,devinfo` calibration
  and PMIC AUXADC usage, Phase-1 I2C sensor scan results and candidates, ACCDET register
  model and verification, flashlight GPIO model, camera stack/lane/endpoint constraints and
  Phase-2 sensor ID probe plan, RTC `0006` epoch fix and audio note.
- `docs/DTS-VERIFICATION.md`: `dtc` compile and binary DTB property-diff verification
  report (12 test combinations, zero compile errors, zero new warnings with both kbuild
  flags and strict full-warning flags, exact changed/added node and property tables,
  invariant checks, and reproduction commands).
- `docs/CONNECTIVITY-USB-ALSA-HAL-NOTES.md` is maintained separately by the connectivity /
  userspace contribution in this PR (USB/ADB, ALSA/audio routing, Wi-Fi, Bluetooth, GPS).

## Related PR components referenced by repo-relative paths

- **Kernel patches** (`patches/`):
  - `patches/0003-mt6357-accdet-extcon.patch` — MT6357 ACCDET driver, MFD cell + IRQ resources, Kconfig `EXTCON_MT6357`.
  - `patches/0004-leds-sy7803-gpio-flashlight.patch` — SY7803 GPIO flashlight driver, Kconfig `LEDS_SY7803_GPIO`.
  - `patches/0005-bq256xx-fix-health-init-and-cv.patch` — BQ256xx health fault source fix, safe battery-info CV/charge-current init, optional `ti,no-battery-psy` property, binding update.
  - `patches/0006-rtc-mt6357-year-epoch.patch` — MT6357 RTC year epoch/range fix gated on both `"xiaomi,dandelion"` machine compatible and `"mediatek,mt6357-rtc"` node compatible.
  - `patches/0007-mt6357-gauge-not-charging-and-charge-full.patch` — MT6357 gauge `NOT_CHARGING` reporting when discharging on VBUS (`ibat < -30 mA`) and `POWER_SUPPLY_PROP_CHARGE_FULL`.
  - `patches/0008-media-i2c-dandelion-cameras-and-lenses.patch` — Phase-2 V4L2 sensor drivers (`VIDEO_HI1337`, `VIDEO_GC5035`, `VIDEO_HI259`, `VIDEO_OV02B`, `VIDEO_GC02M1`) and VCM lens drivers (`VIDEO_CN3927AF`, `VIDEO_GT9769AF`).
  - Maintainer's existing `0001` provides the upstream `mt6357-gauge` driver integration in this tree.

- **Userspace tools and scripts** (`tools/`, `scripts/`, `configs/`):
  - `tools/camera-id-probe/` (`cam_id_probe` external module, compatible `"t210,cam-power-probe"`): staged Phase-1 camera power/clock/reset sequencing and read-only I2C ID probing (output in `dmesg` / kernel log).
  - `tools/v4l2-querycap/`: V4L2 `VIDIOC_QUERYCAP` verification for `/dev/video*` (built in our `#215` test as `v4l2-querycap`).
  - `tools/alsa-tool/`, `tools/bt-hci-test/`, `tools/wifi-scan/`, `tools/gps-nmea/`: ALSA device diagnostics, Bluetooth HCI socket tests, `nl80211` Wi-Fi scan, GPS NMEA reader (documented in `docs/CONNECTIVITY-USB-ALSA-HAL-NOTES.md`).
  - `scripts/ffs-adb-supervisor.sh` and `scripts/connectivity-loader.sh`: userspace FunctionFS ADB supervision and connectivity bring-up scripts (`docs/CONNECTIVITY-USB-ALSA-HAL-NOTES.md`).
  - `configs/ucm2/`: ALSA UCM2 routing profiles for the existing soundcard (maintainer's README already documents Speaker via GPIO 153 amplifier, headphones, and microphone as working; verified UCM2 routing configs live in `configs/ucm2/`).

## Three safety rules before flashing any DTB

1. **Charger IC SKU check.** Redmi 9A uses different charger ICs by batch/SKU: TI `BQ25601`
   at `0x6b` (verified on our 6 GB MT6765 board) vs SGM41513 at `0x1a` (maintainer's 2 GB
   MT6762G board). Never apply `mt6765-6gb-bq25601-charger.dtsi` without confirming with a
   read-only 1-byte scan `i2cdetect -y -r 5` on the target phone that `0x6b` ACKs and `0x1a`
   does not (`-r` is required because MT6765 disables `I2C_FUNC_SMBUS_QUICK`).
2. **PMIC `keys` child order and gauge `power-supplies` anti-pattern.** Never delete or
   reorder `key-power` / `key-home` inside `keys` (they have no label; `mtk-pmic-keys.c` maps
   child 0 to the `powerkey` IRQ and child 1 to `homekey`). Never add `power-supplies` to
   the PMIC `gauge` node — `mt6357_gauge_init_status()` resolves `power-supplies` via
   `of_find_device_by_node()` (platform bus only), which cannot find an I2C charger and
   defers the gauge probe forever. Also remember the power-key 8 s feature is an immediate
   PMIC hardware reset without graceful shutdown.
3. **Camera endpoints and unverified sensors belong in Phase 2 only.** Do not add sensor
   endpoints to `seninf` `port@1` or `port@3` (`seninf` `phy-names` only supplies `"csi0"`
   and `"csi2"`, so `devm_phy_get()` for `"csi1"`/`"csi0b"` fails and breaks all of `seninf`
   `/dev/video*` registration). Even on `port@0` or `port@2`, only add a sensor child node
   and endpoint after `cam_id_probe` confirms the exact sensor ID and that sensor's driver
   is present — otherwise `seninf`'s async notifier never completes and `/dev/video0`
   disappears.
