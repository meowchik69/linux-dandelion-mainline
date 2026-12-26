# Verification Report — Userspace Deliverables

All checks below were run offline in WSL (`Ubuntu-24.04`) and Windows PowerShell. **No phone, ADB, fastboot, serial port, or kernel source/build tree was touched.** Temporary build/test directories were kept outside the deliverable tree (in an isolated WSL ext4 scratch directory outside `/root` permissions issues, and `/tmp/...`), and the deliverable tree was verified clean afterwards.

## 1. Deliverables hygiene & privacy audit (final tree)

- Final deliverable file count: **79 files** (78 + this `VERIFICATION.md`).
- **Zero `.so`, `.o`, `.ko`, `.fw`, or `.bin` files** and **zero `build/`, `out/`, or `__pycache__/` directories** in the deliverables tree.
  - `tools/audio-hal/` was **removed** from default tools and moved to `optional/redroid-stub-hal-audio/`.
- All files decode as **UTF-8** and have **zero `\r` (CRLF) bytes** (LF-only line endings).
- Recursive scan of every deliverable file (including this file) for forbidden strings passed with **0 matches** (literal forbidden tokens are intentionally not reproduced in this report so the report itself stays grep-clean):
  - **Device serials**: the two phone serial strings provided in the task prompt (**0 occurrences**).
  - **Personal host & Windows paths**: Windows drive-letter paths matching regex `[A-Za-z]:[\\/]` (zero matches), WSL Windows mount prefixes `/mnt/<letter>/` for host drives (zero matches), personal username subdirectory (`Users\<username>` / username string — zero matches), and local worktree folder name `t210-parity` (zero matches).
  - **Hardcoded local test / kernel build paths**: local `t210` test-prefix paths under `/data/local/tmp` (zero matches) and local kernel source/build root prefix `/root/src` (zero matches).
  - `MOD_DIR` in `tools/camera-id-probe/run_cam_probe.sh` defaults to `${MOD_DIR:-/data/local/tmp/cam-probe}` (configurable via env; generic non-test directory name).
- Script permissions: `chmod 0755` applied to all `.sh` / `.bash` / `.py` files and `0755` to directories (`0644` for other source/docs files). (NTFS mount under WSL may mask exec bits; lead's git staging can normalize `100755`).

## 2. Syntax checks (`sh -n`, `bash -n`, Python AST)

| Script | Check(s) | Result |
|---|---|---|
| `scripts/connectivity-loader.sh` | `sh -n`, `bash -n` | PASS |
| `scripts/ffs-adb-supervisor.sh` | `sh -n`, `bash -n` | PASS |
| `scripts/test_ffs_adb_supervisor.bash` | `bash -n` | PASS |
| `tools/bt-mgmt-set-addr/build.sh` | `sh -n` (`#!/usr/bin/env bash`, POSIX-clean) and `bash -n` | PASS |
| `tools/bt-hci-test/build.sh` | `sh -n` and `bash -n` | PASS |
| `tools/wifi-scan/build.sh` | `sh -n` and `bash -n` | PASS |
| `tools/gps-nmea/build.sh` | `sh -n` and `bash -n` | PASS |
| `tools/v4l2-querycap/build.sh` | `sh -n` and `bash -n` | PASS |
| `tools/alsa-tool/build.sh` | `sh -n` and `bash -n` | PASS |
| `tools/camera-id-probe/run_cam_probe.sh` | `sh -n` and `bash -n` | PASS |
| `optional/redroid-stub-hal-audio/build_hal.sh` | `sh -n` and `bash -n` | PASS |
| `tools/wifi-scan/gen_nl80211_defs.py`, `optional/redroid-stub-hal-audio/build_hal.py`, `install_audio_hal.py` | `ast.parse` (no `.pyc` written) | PASS |

## 3. Freestanding AArch64 tools — clean out-of-tree builds & ELF verification

Each `build.sh` was run from a fresh copy outside deliverables (`clang` 18.1.3 with `-fuse-ld=lld` for `bt_mgmt_set_addr`). Every binary was verified with `file` and `llvm-readelf -h` (`ELF64`, `EXEC`, `Machine: AArch64` = `EM_AARCH64`), plus program headers / dynamic section (`readelf -l` has **no `INTERP`**, `readelf -d` has **no `NEEDED`**).

| Binary | Size | sha256 (verified test build) | `file` / `readelf -h` |
|---|---:|---|---|
| `bt_mgmt_set_addr` | 7024 B | `e674951f4f8636d5a61c6992cd0e49f4a896c916cf3272b01993c5aec3943997` | `ELF 64-bit LSB executable, ARM aarch64 ... statically linked`; `ELF64`, `Machine: AArch64`; no `INTERP`/`NEEDED` |
| `bt_hci_user_test` | 4880 B | `5f68878b6912ec9d875c204d453070d11b07782c6294bcedbb7694467797fa6b` | Same static `ELF64` `EM_AARCH64`, no `INTERP`/`NEEDED` |
| `nl80211_scan` | 6320 B | `068cc9857f3c347132aaf99df0b97cf3503a8923d96451ede41aa31b67454b9b` | Same static `ELF64` `EM_AARCH64`; `gen_nl80211_defs.py` regenerated header from `$KERNEL_SRC/include/uapi/linux/nl80211.h` cleanly |
| `gps_nmea_test` | 2272 B | `02910a940d0f8ae918d99b29d863f0f1838f0b37a5e2a84640d5699e9025245b` | Same static `ELF64` `EM_AARCH64` |
| `v4l2-querycap` | 3520 B | `e578e52eea06e328421bd209979e829371df1da4253f55253de8907f1d20336c` | Same static `ELF64` `EM_AARCH64` |
| `alsa_tool` | 67488 B | `da3b2115a6da7138a4bc75c4f59ba580318a82f265bb8e14f2e123ab76443f1c` | Same static `ELF64` `EM_AARCH64` (`-Wall -Wextra -Werror`) |

Additional checks for `bt_mgmt_set_addr`:
- Built both via explicit `OUT=<temp_dir>/bt_mgmt_set_addr` environment override and via default `./build.sh` in an isolated `/tmp` staging copy — both produced static `ELF64` `EM_AARCH64`.
- Host x86_64 unit test of MAC parser and packed protocol layouts passed: `BTMGMT helper & struct layout tests PASS (hdr=6, ev_cc=9, rp_cfg=10, LE addr ok)` — confirms `"22:67:65:00:00:42"` encodes to `{0x42, 0x00, 0x00, 0x65, 0x67, 0x22}`, multicast-bit rejection checks the **first displayed octet** (`out_le[5] & 1` — a real bug caught and fixed by the unit test), all-zero/all-`0xff`/bad-format rejected, and struct sizes `sizeof(btmgmt_hdr)==6`, `sizeof(ev_cmd_complete)==9`, `sizeof(rp_read_config_info)==10` match `include/net/bluetooth/mgmt.h`.

## 4. Optional 32-bit Android audio HAL (`optional/redroid-stub-hal-audio/`)

Built only in a temp staging copy (never inside deliverables) with NDK `28.2.13676358` (`ANDROID_NDK_HOME` exported, `./build_hal.sh --clean`):

- `build_hal.py` built-in ABI checks: **PASS**.
- `file` output: `ELF 32-bit LSB shared object, ARM, EABI5 version 1 (SYSV), dynamically linked, not stripped` (`ELF32`, `Type: DYN`, `Machine: ARM`).
- Size: **60032 B**, sha256 `eb2f52fdba08235a01be1d5d795fcf442616d3e8cda3819d86dac22a1bd13958` (identical to pre-move build — source unchanged except comments).
- `SONAME`: `audio.primary.default.so`. `DT_NEEDED` only: `liblog.so`, `libc.so`, `libm.so`, `libdl.so`.
- Dynamic defined symbols only: `HMI` and `HAL_MODULE_INFO_SYM` (tinyalsa hidden).
- `install_audio_hal.py` tests:
  - `--dry-run`: PASS (`DRY RUN COMPLETE (nothing executed on phone)`).
  - Stub-only environment (`--local-root` temp dir with 8016-byte stub `audio.primary.default.so`): install + uninstall round-trip **PASS** (`STUB_GUARD_OK`).
  - LineageOS / non-stub environment (`--local-root` temp dir with 90000-byte `audio.primary.default.so`): install without `--force-non-stub` **refused with exit code `9`** and error `REFUSING to overwrite non-stub audio HAL` — **PASS**. With explicit `--force-non-stub` it succeeds — **PASS**.
  - Default build scripts never build or install this HAL.

## 5. USB FunctionFS ADB supervisor mock tests (`scripts/test_ffs_adb_supervisor.bash`)

Run in WSL as unprivileged `nobody` using (`$DELIV` = deliverables `userspace` root directory):

```sh
setpriv --reuid=65534 --regid=65534 --clear-groups --no-new-privs -- \
  bash "$DELIV/scripts/test_ffs_adb_supervisor.bash"
```

Also run identically from a temporary `/tmp` copy outside deliverables (exit code `0` both ways; test cleans up its own fixtures). Exact output:

```text
PASS normal-attach (rc=0, active_s=59, events=10)
PASS kernel-214-accepted (rc=0, active_s=59, events=10)
PASS wrong-kernel (rc=77, active_s=0, events=1)
PASS slow-ready-18s (rc=0, active_s=159, events=10)
PASS transient-bind-fail-2 (rc=0, active_s=144, events=22)
PASS bind-always-fail-acm-fallback (rc=0, active_s=0, events=127)
PASS adbd-crash-autorecover (rc=0, active_s=190, events=14)
PASS usb-disable-then-reenable (rc=0, active_s=159, events=19)
PASS signal-real-kill (rc=0, active_s=39, events=10)
ALL 9 RESILIENT ADB SCENARIOS PASSED
PASS env-parameterization-and-exact-release (rc=0, active_s=59, events=10)
```

**Result: 9/9 core scenarios PASSED + 1/1 environment-parameterization scenario PASSED (10/10 total, exit code 0).**

## 6. `connectivity-loader.sh` mock suite (11 isolated sandbox cases, no real `insmod`)

`sh -n` + `bash -n` pass; static scan confirmed no forced `rmmod -f`/`--force` and no `rmmod wmt_drv` invocations. Sandbox tests with mocked `insmod`, `rmmod`, `bt_mgmt_set_addr`, `hciconfig`, `setprop`, and sys/dev/proc trees:

1. `full_flow`: `insmod` order verified (`mtk_btif_drv.ko` < `wmt_drv.ko`, `wmt_chrdev_wifi.ko` < `wlan_drv_gen4m.ko`); `wifi-on`/`wifi-off` create/remove `wlan0`+`phy0`; `setprop vendor.connsys.driver.ready yes`/`no` recorded; `load-bt` runs `bt_mgmt_set_addr 22:67:65:00:00:42 0 --up` and `hciconfig hci0 up`; **0 `rmmod` calls** on normal flow. PASS.
2. `wifi_off_no_modules`: exits non-zero cleanly without touching modules. PASS.
3. `fail_missing_fw`: refuses to load `wmt_drv.ko` when `WMT_SOC.cfg` missing. PASS.
4. `timeout_no_stpwmt`: bounded timeout (never hangs), leaves `wmt_drv` resident, no `rmmod`. PASS.
5. `partial_gen4m_fail`: `wlan_drv_gen4m` failure leaves `wmt_drv` resident, never force-removes. PASS.
6. `already_loaded`: pre-existing modules in `/proc/modules` skipped by `insmod` and never `rmmod`ed. PASS.
7. `bt_missing_tool`: fails clearly if `bt_mgmt_set_addr` is missing; only leaf `btmtk_wmt` non-forced rollback, `wmt_drv` stays resident in `/proc/modules`. PASS.
8. `bt_bad_mac_rejected` (mock tool failure): `load-bt` propagates non-zero failure instead of reporting BT ready. PASS.
9. `wmt_wifi_delayed`: `/dev/wmtWifi` appearing ~2s after module load is handled by the 30s retry-wait. PASS.
10. `setprop_ready`: when `setprop` is absent from `PATH`, `wifi-on` succeeds and never invokes `setprop`. PASS.
11. `bt_auto_mac`: `BT_BDADDR=auto` invokes `bt_mgmt_set_addr --auto 0 --up`. PASS.

Overall: **ALL CONNECTIVITY-LOADER MOCK CHECKS PASSED (11/11 cases)**.

## 7. UCM2 configuration static checks

- `configs/ucm2/conf.d/mt6765-mt6357/dandelion.conf` and `configs/ucm2/Dandelion/HiFi.conf` use `Syntax 4`, match card driver name `mt6765-mt6357`, reference `File "/Dandelion/HiFi.conf"` matching the relative layout, use `PlaybackPCM "hw:${CardId},0"` / `CapturePCM "hw:${CardId},2"` with `PlaybackChannels 2` and `CaptureChannels 2`, and include the 4 verified AFE interconnect `BootSequence` lines (`ADDA_DL_CH1 DL1_CH1`, `ADDA_DL_CH2 DL1_CH2`, `UL1_CH1 ADDA_UL_CH1`, `UL1_CH2 ADDA_UL_CH2`).
- Note: UCM2 runtime activation (`alsaucm`) requires target hardware / alsa-lib on device and is left for lead's live run.

## 8. Items pending live hardware run (for lead to append)

- `tools/camera-id-probe/README.md` `## Live test results`: `Pending — lead updates after hardware run` (module `.ko` build on kernel 7.3.8 tree + chip ID readback).
- `tools/bt-mgmt-set-addr/`: offline build, ELF headers, and ABI unit tests passed; live BTMGMT `BTMGMT_SET_BDADDR_PASS` on `btmtk_wmt` to be confirmed on `#216`.
- `optional/redroid-stub-hal-audio/README.md`: `Live Android AudioFlinger/AudioTrack/AudioRecord test: pending hardware run` (and should only ever be run on a stub-vendor image, never on LineageOS).
