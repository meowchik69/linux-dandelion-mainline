# Mainline Linux 7.3.8 for Xiaomi Redmi 9A (`dandelion`, MT6762G/MT6765)

Mainline kernel patchset, device trees, custom drivers, and build configs for **Xiaomi Redmi 9A (`dandelion`, MediaTek MT6762G / Helio G25, PMIC MT6357, 2 GB LPDDR4X, 32 GB eMMC)**.

Based on [`haretic/android-kernel-mt6765-rabbitr1`](https://github.com/haretic/android-kernel-mt6765-rabbitr1) (commit `61713405aa5bfda97fad57d6f1aed003fad2ea2b`, Linux `7.3.8`).

## Hardware Support Status

| Component | Status | Notes |
| --- | --- | --- |
| **Boot / Serial / Ramoops** | Working | Chainloaded via U-Boot / `uniLoader`; UART0 `0x11002000`, ramoops `0x47c90000` |
| **CPU DVFS (`mtk-cpufreq`)** | Working | `policy0` 900–2300 MHz, `policy4` 400–1800 MHz (`schedutil`) |
| **RAM stability (MD1 reserve)** | Working | EMI-MPU modem window `0x8d000000..0x96800000` reserved `no-map` in DTB |
| **Display (`mediatek-drm`)** | Working | DSI `720x1600@60Hz`, backlight `/sys/class/backlight/14014000.dsi.0`, `mtk_disp_ovl.c` adds `RGBX8888`/`RGBA8888`, `mtk_drm_drv.c` sets `min_width=1, min_height=1` |
| **Touchscreen (`NT36525B`)** | Working | Custom SPI driver `novatek-nt36525-spi.c` (`spi3.0`, 10-finger multitouch, fw `novatek_ts_djn_fw.bin`) |
| **GPU (`PowerVR GE8320`)** | Working | Open-source `drm/imagination` (`BVNC 22.87.104.18`, `rogue_22.87.104.18_v1.fw`). **Use `450 MHz @ 900 mV` + `slc_bypass=1` + `mmu_slc_bypass=1` + sync MMU flush on Android/MT6762G** |
| **Wi-Fi (`MT6765 CONNSYS`)** | Working | `mtk_btif_drv.ko`, `wmt_drv.ko`, `wmt_chrdev_wifi.ko`, `wlan_drv_gen4m.ko` (`wlan0`) |
| **Audio (`MT6765 AFE + MT6357`)** | Working | Speaker (GPIO 153 amp), Headphones (3.5 mm), Internal Mic; `COMP_DUMMY()` fix in `mt6765-mt6357.c` |
| **Battery (`mt6357-gauge`)** | Working | Real percentage, voltage, current, temp, charging status |
| **Vibration (`MT6357 VIBR`)** | Working | `regulator-haptic` (`mt6357_vibr_reg`) |
| **Buttons** | Working | `Vol+`/`Vol-` via `kp@10010000`, `Power` via MT6357 |
| **USB (`musb-hdrc.0`)** | Working | `g_ether` (Linux) / `adb` (Android) |
| **eMMC / microSD** | Working | `mmc0` (`~42 MiB/s` in U-Boot) and `mmc1` |
| **I2C Charger (`SGM41513`)** | Partial | Responds on `i2c-5` (`0x1a`); dedicated kernel driver not wired |
| **LPDDR4X (`2392–3200 MT/s`)** | Partial | Bootloader (LK) leaves DRAM fast (`DVFSRC_EN=0`, measured `7.22 GB/s` 4-thread read vs `6.14 GB/s` ceiling of `1534 MT/s`; stock logs `ddr=[3][3200]`). Dynamic DVFSRC scaling does not work (`mtk-dvfsrc-dram` timed out `-110`, stock 4.19 also logs `spm init fails: -2`) |
| **Suspend / `cpuidle`** | Not working | Booted with `cpuidle.off=1` |
| **I2C Sensors (accel/prox/light)** | Not working | `i2c0..i2c4` not enabled yet |
| **Cameras / Flashlight** | Not working | Not enabled |
| **Bluetooth / Cellular (MD1)** | Not working | Optional / out of scope |

## Critical GPU Notes (PowerVR GE8320 on MT6762G)

1. **`450 MHz @ 900 mV` (`449 MHz` actual)** is the stable point on binned MT6762G silicon for Android UI. `650/520 MHz @ 900 mV` trigger `Guilty lockup`.
2. **Required kernel workarounds** (included in `patches/0002-powervr-ge8320-mt6765.patch`):
   - `powervr.slc_bypass=1` (`ROGUE_CR_SLC_CTRL_BYPASS_ALL_EN` in `pvr_fw_startstop.c`)
   - `powervr.mmu_slc_bypass=1` (`pvr_mmu.c`)
   - Synchronous MMU flush (`pvr_mmu_flush_exec(pvr_dev, true)` in `pvr_job.c` + `PVR_MMU_SYNC_LEVEL_2_FLAGS` in `pvr_mmu.c`)
   - `wmb()` after MIPS firmware page-table writes (`pvr_vm_mips.c`)
3. **Do NOT enable** `powervr.fw_dm_overlap_disable=1` (causes `0x8000220540` page-fault storm) or `powervr.active_pm_ms=1000` (causes frequent `Guilty lockup` regressions).

## Building

Requires LLVM/Clang (`clang`, `ld.lld`, `llvm-ar`, `llvm-nm`, `llvm-objcopy`).

```bash
git clone https://github.com/haretic/android-kernel-mt6765-rabbitr1.git linux-src
git -C linux-src checkout 61713405aa5bfda97fad57d6f1aed003fad2ea2b

# For Linux (Arch / postmarketOS / generic):
./scripts/apply-and-build.sh linux

# For Android (LineageOS 24):
./scripts/apply-and-build.sh android
```

## Required External Firmware (not bundled here)

Place these in `/lib/firmware/` (Linux) or `/vendor/firmware/` (Android):
- `powervr/rogue_22.87.104.18_v1.fw` — PowerVR GE8320 firmware
- `novatek_ts_djn_fw.bin` — Novatek NT36525B (`DIJING`) touch firmware
- `WIFI_RAM_CODE_soc1_0_1_1.bin`, `soc1_0_patch_mcu_1_1_hdr.bin`, `soc1_0_ram_wifi_1_1_hdr.bin`, `soc1_0_ram_mcu_1_1_hdr.bin`, `soc1_0_ram_bt_1_1_hdr.bin`, `WMT_SOC.cfg`, `BT_FW.cfg` — MT6765 CONNSYS Wi-Fi firmware

## Directory Layout

| Path | Description |
| --- | --- |
| `patches/0001-dandelion-mainline-7.3.8.patch` | Full kernel diff against `haretic/android-kernel-mt6765-rabbitr1` |
| `patches/0002-powervr-ge8320-mt6765.patch` | Standalone PowerVR GE8320 fix patch |
| `dts/` | `mt6762g-xiaomi-dandelion.dts` (Linux) and `mt6762g-xiaomi-dandelion-android.dts` (Android) |
| `drivers/panel/` | `panel-novatek-nt36525b-dijing.c` |
| `drivers/touchscreen/` | `novatek-nt36525-spi.c` |
| `configs/` | `dandelion-linux.config` (`CONFIG_DRM_POWERVR=m`) and `dandelion-android.config` (`CONFIG_DRM_POWERVR=y`) |
| `scripts/apply-and-build.sh` | Automated patch + build script |

## Optional Peripheral Parity Extensions (PR)

Additive peripheral drivers, bug fixes and DTS fragments for dandelion (`patches/0003`–`0008`, `dts/dtsi/`, `configs/ucm2/`, `userspace/`). The default build and original `mt6762g-xiaomi-dandelion.dts` are unchanged; to build with the parity extras:

```bash
# Opt-in parity build (separate -parity DTB generated, original DTS untouched):
./scripts/apply-and-build.sh android --with-parity --with-accdet

# Only on boards whose i2c5 ACKs TI BQ25601 at 0x6b (6 GB SKU; check with `i2cdetect -y -r 5` first):
./scripts/apply-and-build.sh android --with-parity --with-accdet --with-charger-bq25601
```

See `docs/DTS-PARITY-OVERVIEW.md`, `dts/dtsi/README.md`, and `docs/CONNECTIVITY-USB-ALSA-HAL-NOTES.md` for full details, charger SKU warnings, camera bring-up status and userspace tools.
