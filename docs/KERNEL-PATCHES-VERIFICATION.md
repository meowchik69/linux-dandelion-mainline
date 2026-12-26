# Kernel Driver Patches Verification Report

Scope: self-contained patches `0003`–`0008` for `meowchik69/linux-dandelion-mainline`, each generated as `git diff` against base commit `640f409f98a842e798df2a0488e35a1f0d2523d6` (`haretic` `61713405` + maintainer `0001` patch + `dts`/driver files).

## Summary

- **Individual `git apply --check` on clean `640f409f98a8`**: PASS (6/6, without any other PR patch applied).
- **Combined `git apply --check` and `git apply` of all 6 patches**: PASS (also verified independently by lead in sequential order: APPLY_OK for all 6).
- **Disjoint file sets**: all 6 patches touch mutually disjoint file paths (verified programmatically).
- **Self-contained new files**: all 10 new `.c`/`.h` files are included as `new file mode 100644` hunks inside the patches and were verified to be created on disk by `git apply` itself.
- **No custom PMIC ADC / No DTS hunks**: none of these patches adds `mt6357-auxadc.c` or modifies mainline `mt6359-auxadc.c` (PMIC ADC uses mainline `mt6359-auxadc.c` and `&pmic_adc`). DTS files under `arch/arm64/boot/dts` are excluded (provided separately).
- **Compilation**: `ARCH=arm64 LLVM=1 -j4`, clang 18.1.3, isolated output dir `O=/root/src/pr-kdrv-out`.
- **Warnings / errors in our files**: **0 warnings, 0 errors** — verified with both default kernel flags and `KCFLAGS=-Werror` on all 13 `.o` targets and 10 `.ko` modules (compile + `modpost` + `modfinal`).
- **Cleanliness after verification**: worktree `/root/src/pr-wt-kdrv` was removed via `git worktree remove --force`; `/root/src/pr-haretic-src` remains clean at `640f409f`.

## Patches

| Patch | Description | Individual `apply --check` | CR count | SHA-256 (first 16) |
| --- | --- | --- | --- | --- |
| `0003-mt6357-accdet-extcon.patch` | MT6357 ACCDET 3.5mm headset jack driver (extcon + input switches), Kconfig/Makefile entries, and mt6357 MFD cell resources. | PASS | 0 | `9d03bc3c3233c530` |
| `0004-leds-sy7803-gpio-flashlight.patch` | SY7803 GPIO torch/strobe flash LED driver (LEDS_SY7803_GPIO) with Kconfig and Makefile entries. | PASS | 0 | `cfe67b0a913aff69` |
| `0005-bq256xx-fix-health-init-and-cv.patch` | BQ256xx charger health status (chrg_fault vs chrg_stat), missing-battery-info init safety and CV/charge current defaults, error-path battery info release, optional ti,no-battery-psy property (+ binding yaml). | PASS | 0 | `462ec4097db92c98` |
| `0006-rtc-mt6357-year-epoch.patch` | MT6357 RTC 1968 year epoch offset handling for xiaomi,dandelion (read/set time and alarm, range_min/max, year_offset field). | PASS | 0 | `970db3345df5dac0` |
| `0007-mt6357-gauge-not-charging-and-charge-full.patch` | MT6357 gauge generic status reports NOT_CHARGING when discharging current < -30 mA, and exposes POWER_SUPPLY_PROP_CHARGE_FULL. | PASS | 0 | `9307fbab94ea1e41` |
| `0008-media-i2c-dandelion-cameras-and-lenses.patch` | Five camera sensor V4L2 subdev drivers (HI1337, GC5035, HI259, OV02B, GC02M1) and two VCM lens drivers (CN3927AF, GT9769AF) with Kconfig and Makefile entries. | PASS | 0 | `855ae71dd97ecf52` |

Full SHA-256 hashes:

```text
9d03bc3c3233c530f2efc3c3425e21a103c3e1c6dc038151732e4dd350486a36  0003-mt6357-accdet-extcon.patch
cfe67b0a913aff69f7140e4d19e96802fa5a897feb74f53be90a74de6bd148c1  0004-leds-sy7803-gpio-flashlight.patch
462ec4097db92c98bec6909a5113738aaf45414c08f8f3ef58c4cdf484f47c45  0005-bq256xx-fix-health-init-and-cv.patch
970db3345df5dac003abbfc4a7fce9811611120de167b37638d0e52ae2be04d9  0006-rtc-mt6357-year-epoch.patch
9307fbab94ea1e4159aff8de62af8b43c7869bd2e37bb056e2d30e73ca01f94a  0007-mt6357-gauge-not-charging-and-charge-full.patch
855ae71dd97ecf52c657ea5595edd0f3ea08445e160e36a77e3204b663057390  0008-media-i2c-dandelion-cameras-and-lenses.patch
```

### Files touched by each patch

- **`0003-mt6357-accdet-extcon.patch`**
  - `drivers/extcon/Kconfig` (+18/-0)
  - `drivers/extcon/Makefile` (+1/-0)
  - `drivers/extcon/mt6357-accdet.c` (+934/-0) (new file)
  - `drivers/extcon/mt6357-accdet.h` (+271/-0) (new file)
  - `drivers/mfd/mt6397-core.c` (+11/-0)
- **`0004-leds-sy7803-gpio-flashlight.patch`**
  - `drivers/leds/Kconfig` (+9/-0)
  - `drivers/leds/Makefile` (+1/-0)
  - `drivers/leds/leds-sy7803.c` (+291/-0) (new file)
- **`0005-bq256xx-fix-health-init-and-cv.patch`**
  - `Documentation/devicetree/bindings/power/supply/bq256xx.yaml` (+7/-0)
  - `drivers/power/supply/bq256xx_charger.c` (+42/-37)
- **`0006-rtc-mt6357-year-epoch.patch`**
  - `drivers/rtc/rtc-mt6397.c` (+37/-5)
  - `include/linux/mfd/mt6397/rtc.h` (+2/-0)
- **`0007-mt6357-gauge-not-charging-and-charge-full.patch`**
  - `drivers/power/supply/mt6357-gauge.c` (+5/-1)
- **`0008-media-i2c-dandelion-cameras-and-lenses.patch`**
  - `drivers/media/i2c/Kconfig` (+70/-0)
  - `drivers/media/i2c/Makefile` (+7/-0)
  - `drivers/media/i2c/cn3927af.c` (+298/-0) (new file)
  - `drivers/media/i2c/gc02m1.c` (+856/-0) (new file)
  - `drivers/media/i2c/gc5035.c` (+887/-0) (new file)
  - `drivers/media/i2c/gt9769af.c` (+294/-0) (new file)
  - `drivers/media/i2c/hi1337.c` (+1224/-0) (new file)
  - `drivers/media/i2c/hi259.c` (+934/-0) (new file)
  - `drivers/media/i2c/ov02b.c` (+854/-0) (new file)

## Scope & Maturity Notes

- **Camera maturity (0008)**: V4L2 subdevice drivers with Kconfig/Makefile entries and DT compatible bindings, compiling cleanly into `.ko` modules (verified with `KCFLAGS=-Werror` and `modpost`). On the Redmi 9A target board, **sensor I2C bus addresses and power-on timing still need verification via `cam_id_probe`** (the stock 4.19 merged DT contains multi-SKU template nodes, so all listed sensors cannot be assumed to exist simultaneously). **MTK ISP / Seninf full-frame capture and calibration are not yet completed.** PR descriptions must not claim camera works in Android.
- **Audio scope**: mt6765-mt6357 soundcard + GPIO 153 amplifier already works on dandelion; verified ALSA mixer/UCM routing provided in configs/ucm2/ Userspace UCM2/mixer configs are kept out of these kernel patches so they do not conflict with meowchik69's LineageOS 24 audio HAL/UCM. Upstream `haretic` commit `be31bad6cb` (`mt6765-dai-adda.c` `hw_params` using `regmap_write` over DAPM enable bits) is intentionally **not** included because that ADDA change is unverified for phone-call scenarios on dandelion.

## Build Verification

See `BUILD-VERIFICATION.md` for the build summary and `logs/build-drivers.log` for the complete unedited build log.

## Hygiene Self-Check

- Line endings: `CR` byte count = 0 in every patch and all deliverable `.md`/`.json`/`.log` files (pure LF).
- Forbidden strings checked and absent: project phone serial numbers, personal Windows/WSL paths, and staging directory names (none of the literal strings appear in any deliverable file).
- No binary patches / firmware blobs (`GIT binary patch` and `Binary files` absent).
- No temporary `.o`/`.ko` files or work scripts in `pr-deliverables/kernel/`.

## Additional Caveats

- 0005: bq256xx_charger.c supports ti,no-battery-psy (documented in Documentation/devicetree/bindings/power/supply/bq256xx.yaml) to skip registering the battery power supply when a separate gauge psy is used. Note bq256xx.yaml still lists monitored-battery under required:; DTS should keep a valid monitored-battery phandle (or update the binding's required list separately) for dtbs_check compliance.
- 0005: bq256xx_hw_init error-path cleanup uses a put_bat_info label with an if (bat_info) guard before power_supply_put_battery_info(), because that helper dereferences info unconditionally.
- 0006: RTC year_offset=68 (1968 epoch) activates when of_machine_is_compatible("xiaomi,dandelion") and the RTC platform device is compatible "mediatek,mt6357-rtc" (matching maintainer DTS root compatible "xiaomi,dandelion" and MFD mt6357-rtc cell).
- 0007: mt6357-gauge.o is linked into composite mt6357-battery.o (obj-$(CONFIG_BATTERY_MT6357)), not built as a standalone module. Verified via explicit drivers/power/supply/mt6357-gauge.o target with CONFIG_BATTERY_MT6357=y.
- Build config note for modpost: /path/to/linux-src/Module.symvers was generated with lock-debug symbols enabled (DEBUG_KERNEL, DEBUG_SPINLOCK, DEBUG_MUTEXES, DEBUG_RT_MUTEXES, DEBUG_WW_MUTEX_SLOWPATH), which changes mutex references to mutex_lock / mutex_init_generic, whereas pr-haretic-android.config has DEBUG_KERNEL=n. In the isolated verification O=/.config those lock-debug options were enabled to match Module.symvers. Neither pr-haretic-android.config nor /path/to/linux-src was modified, and Pass A default-flags builds verified the 13 .o targets as well.
- Linux 7.3.8 Kbuild note for in-tree sources under M=: M= does not read obj-$(CONFIG_...) from .config (pass CONFIG_FOO=m explicitly on the command line) and M= modfinal requires make modules_prepare first (to generate scripts/module.lds). Passing MO=<dir under O> keeps all module build artifacts inside O=.
- Compile/link/modpost verified on clang 18.1.3 with LLVM=1 -j4 and KCFLAGS=-Werror; hardware runtime behavior on the phone is outside this subagent's scope.
