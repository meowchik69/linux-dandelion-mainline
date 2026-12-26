# Connectivity Module Loader (`connectivity-loader.sh`)

Helper script (POSIX `/bin/sh` — compatible with `bash`, `dash`, `busybox ash`, and Android `mksh`) for loading and power-toggling the MT6765 CONNSYS modules on Redmi 9A (`dandelion`) running Linux 7.3.8.

**Companion**: see `../docs/CONNECTIVITY-USB-ALSA-HAL-NOTES.md` for full firmware provenance, kernel config flags, BlueZ/GPS integration boundaries, and the `userspace_init_fs` firmware root explanation.

## Configuration (environment variables)

| Variable | Default | Description |
|---|---|---|
| `MODULE_DIR` | `./modules` | Directory containing the `.ko` files (no hardcoded absolute path) |
| `FIRMWARE_DIR` | `/vendor/firmware` | Directory containing the CONNSYS firmware files (also written to `/sys/module/firmware_class/parameters/path`) |
| `WMT_TIMEOUT` | `15` | Bounded seconds to wait for `/dev/stpwmt` after loading `wmt_drv.ko` |
| `WMT_WIFI_TIMEOUT` | `30` | Bounded seconds to wait for `/dev/wmtWifi` to appear before powering Wi-Fi on |
| `WIFI_ON_TIMEOUT` | `30` | Bounded seconds to wait for `wlan0` and a `phy*` after Wi-Fi RF on |
| `BT_BDADDR` | `22:67:65:00:00:42` | Locally administered unicast public BDADDR passed to `bt_mgmt_set_addr` during `load-bt`. Set to `auto` to derive a deterministic local unicast address from an FNV-1a hash of `/sys/block/mmcblk0/device/cid` (raw CID is never printed or hardcoded). |
| `BT_MGMT_SET_ADDR` | auto-detected | Path to the `bt_mgmt_set_addr` binary (defaults: `../tools/bt-mgmt-set-addr/bt_mgmt_set_addr` relative to the script, `$MODULE_DIR/bt_mgmt_set_addr`, `/usr/local/bin/bt_mgmt_set_addr`, or `bt_mgmt_set_addr` in `PATH`). |

`MODULE_DIR` and `FIRMWARE_DIR` must contain regular files; the script never downloads firmware and never bundles `.bin`/`.fw` files.

### Required kernel modules (build from `drivers/staging/mtk-connectivity` in your kernel tree)

- Common (required by all): `mtk_btif_drv.ko`, `wmt_drv.ko`
- Wi-Fi: `wmt_chrdev_wifi.ko`, `wlan_drv_gen4m.ko`
- Bluetooth (BlueZ HCI path): `btmtk_wmt.ko`
- GPS: `gps_drv.ko`

Example build (for a configured kernel build tree matching your exact running kernel's `vermagic`/ABI):

```sh
export KERNEL_SRC=/path/to/kernel-src
export KBUILD_OUT=/path/to/kernel-build-output
make -C "$KERNEL_SRC" O="$KBUILD_OUT" M=drivers/staging/mtk-connectivity ARCH=arm64 LLVM=1 -j4 modules
```

Collect the 6 `.ko` files into a `modules/` directory and place the required firmware files (listed by **filename only** below) in `/vendor/firmware` (or set `FIRMWARE_DIR`).

### Required helper binary for `load-bt`: `bt_mgmt_set_addr`

`load-bt` provisions a public Bluetooth address via **standard BTMGMT** using `bt_mgmt_set_addr` (built from `../tools/bt-mgmt-set-addr/` with `clang` and lld — freestanding static AArch64 ELF, runs without libc). Place the built `bt_mgmt_set_addr` in `../tools/bt-mgmt-set-addr/bt_mgmt_set_addr` next to this script, inside `$MODULE_DIR`, in `/usr/local/bin`, or in `PATH` (or set `BT_MGMT_SET_ADDR=/path/to/bt_mgmt_set_addr`). If the binary cannot be found, `load-bt` fails with a clear message instead of leaving a half-configured unconfigured `hci0` unnoticed.

Stock Android's proprietary Bluetooth stack (`libbluetooth_mtk.so` + `bt-impl-mediatek.so` talking to `/dev/stpbt` from the proprietary `bt_drv.ko`) is **out of scope** for this script. `load-bt` enables standard BlueZ `hci0` (`btmtk_wmt.ko`).

## Subcommands

Run as root on device (`sh connectivity-loader.sh <cmd>` or `chmod 0755 connectivity-loader.sh`):

```sh
export MODULE_DIR=/path/to/modules          # default ./modules
export FIRMWARE_DIR=/vendor/firmware        # default /vendor/firmware

sh connectivity-loader.sh status            # read-only inspection: modules, nodes, phys, firmware names
sh connectivity-loader.sh load-wifi         # load WMT + Wi-Fi .ko files (does not turn RF on)
sh connectivity-loader.sh wifi-on           # load Wi-Fi modules + printf 1 > /dev/wmtWifi, wait for wlan0 + phy
sh connectivity-loader.sh wifi-off          # printf 0 > /dev/wmtWifi (clean RF off; modules stay loaded)
sh connectivity-loader.sh load-bt           # load WMT + btmtk_wmt.ko, set BDADDR via BTMGMT, bring hciX up
sh connectivity-loader.sh load-gps          # load WMT + gps_drv.ko -> creates /dev/stpgps and /dev/gps_emi
```

Then follow up with the matching tools in `../tools/`:
- After `wifi-on`: `ip link set wlan0 up`, then `../tools/wifi-scan/nl80211_scan` (built with `tools/wifi-scan/build.sh`).
- After `load-bt`: `hci0` is provisioned via **BTMGMT** and brought up (`HCIDEVUP`) by `bt_mgmt_set_addr` (plus `hciconfig hci0 up` if BlueZ tools `hciconfig` is installed). Manage it with standard BlueZ tools (`bluetoothctl`, `btmgmt`, `bluetoothd`). The low-level user-channel tool `../tools/bt-hci-test/bt_hci_user_test` is kept **only** for diagnostic/experimental testing, not normal bring-up.

## Exact loading sequences

1. **Common WMT bring-up** (runs once; each step checks `/proc/modules` first and skips `insmod` if already loaded):
   1. `insmod $MODULE_DIR/mtk_btif_drv.ko` (BTIF transport; `wmt_drv` links against its `btif_*` symbols). Skipped if already in `/proc/modules`.
   2. Set `/sys/module/firmware_class/parameters/path` to `$FIRMWARE_DIR` (must happen **before** loading `wmt_drv.ko` because `CONFIG_MTK_CONN_WMT_AUTOLAUNCH=y` synchronously requests `WMT_SOC.cfg` inside `module_init`). Also verifies `$FIRMWARE_DIR/WMT_SOC.cfg` exists so `-ENOENT` misconfigurations fail fast with a clear message.
   3. `insmod $MODULE_DIR/wmt_drv.ko` (skipped if already in `/proc/modules`), then **bounded** wait (default 15 s, never infinite) for `/dev/stpwmt` to appear. `/dev/wmtdetect` appearing alone is not enough: `wmt_drv` `module_init` returns 0 even when autolaunch fails firmware download.
   4. **Leave `wmt_drv` resident permanently** — never `rmmod` it.
2. **`load-wifi`**: after common WMT:
   - `insmod wmt_chrdev_wifi.ko` **first**, then
   - `insmod wlan_drv_gen4m.ko` **second**.

   **Order note**: on this build, `wmt_chrdev_wifi` must be inserted **before** `wlan_drv_gen4m` — `wlan_drv_gen4m` `depends` includes `wmt_chrdev_wifi,wmt_drv` (and Android's `insmod` does not resolve dependencies recursively like `modprobe`). `wlan_drv_gen4m` `module_init` registers the `mediatek,wifi` AXI driver probe and WMT WLAN callbacks, but `wlan0` does not appear yet.
   Upstream Wi-Fi sequence summary: `insmod mtk_btif_drv` → `insmod wmt_drv` (resident forever; **NEVER `rmmod`**, **NEVER `rmmod -f`**) → `insmod wmt_chrdev_wifi` → `insmod wlan_drv_gen4m` → `echo 1 > /dev/wmtWifi` (or `printf 1 > /dev/wmtWifi`). After Wi-Fi is on, optionally `setprop vendor.connsys.driver.ready yes` if `setprop` exists (done automatically by `wifi-on` when `setprop` is in `PATH` and succeeds).
3. **`wifi-on`**:
   - Ensures `load-wifi` is done, then **bounded wait** (up to `WMT_WIFI_TIMEOUT`, default **30 s**, never infinite) for `/dev/wmtWifi` to appear (retries, since `wmt_chrdev_wifi` can register slightly later).
   - Writes `1` (`printf 1 > /dev/wmtWifi`), retrying up to 5 times (1 s apart) if the write itself fails while WMT settles.
   - WMT powers CONSYS on, downloads MCU/Wi-Fi patches, triggers `wlanProbe` (downloads Wi-Fi RAM firmware), and registers `wlan0` / `p2p0` / `ap0` and `phy0` (`/sys/class/ieee80211/*`).
   - Bounded wait (default 30 s, `WIFI_ON_TIMEOUT`) for both `/sys/class/net/wlan0` and a `phy` under `/sys/class/ieee80211` (reads `name` if present, else directory name).
   - If `setprop` is available (`command -v setprop`), runs `setprop vendor.connsys.driver.ready yes` (non-fatal if non-Android init rejects it). Does not run DHCP or connect — bring the link up yourself (`ip link set wlan0 up`).
4. **`wifi-off`**:
   - Writes `0` (`printf 0 > /dev/wmtWifi`) for clean RF power off (`mtk_wcn_wmt_func_off(WMTDRV_TYPE_WIFI)`; dmesg logs `WMT turn off WIFI success!`). Modules stay resident; re-enable anytime with `wifi-on`. Runs `setprop vendor.connsys.driver.ready no` if `setprop` exists.
5. **`load-bt`** (standard **BTMGMT** BlueZ flow — not HCI user channel):
   - After common WMT: `insmod btmtk_wmt.ko`, bounded wait (10 s) for `/sys/class/bluetooth/hci*` (`hci0` typically; extracts its numeric index `0` from `hciN`).
   - Runs `bt_mgmt_set_addr <BT_BDADDR> <index> --up` (or `bt_mgmt_set_addr --auto <index> --up` when `BT_BDADDR=auto`).
     - `bt_mgmt_set_addr` opens `socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI)` bound to `HCI_CHANNEL_CONTROL` (`channel = 3`, `hci_dev = 0xffff`), sends `BTMGMT_CMD_READ_CONFIG_INFO` (`0x0037`) to read `missing_options` (`BTMGMT_OPT_PUBLIC_ADDRESS = 1 << 1`), sends `BTMGMT_CMD_SET_PUBLIC_ADDR` (`0x0039`, 6-byte little-endian BDADDR) if missing, verifies `BTMGMT_EV_CMD_COMPLETE` (`0x0001`) with `status == 0` and re-checks `missing_options`, and handles `BTMGMT_EV_UNCONF_INDEX_ADDED` (`0x001d`) + transient `BUSY`/`INVALID_INDEX` retries.
     - On success it prints `BTMGMT_SET_BDADDR_PASS` and, because `--up` is passed, issues `HCIDEVUP` (`0x400448c9`) on an unbound `HCI_CHANNEL_RAW` socket. The script also runs `hciconfig hciX up` if `hciconfig` is installed (harmless if already `UP RUNNING`).
   - **Why BTMGMT is required here**: `btmtk_wmt` (`haretic` commit `f2242087b7`) sets `HCI_QUIRK_INVALID_BDADDR` on the ROM default placeholder address `00:00:46:76:63:01`, leaving `hci0` in BlueZ's **`unconfigured`** state. Kernel `set_public_address` (`net/bluetooth/mgmt.c`) clears `HCI_UNCONFIGURED` once a valid `hdev->public_addr` is stored, registers the normal mgmt index, and queues controller `power_on` — after which `hciconfig`/`HCIDEVUP`/`bluetoothd` all work normally. `set_public_address` rejects requests if the controller is already powered on, which is why `load-bt` calls `bt_mgmt_set_addr` **without** powering it on first.
   - BlueZ vs Android proprietary path: `btmtk_wmt.ko` is the **BlueZ HCI** driver (STP-over-BTIF via BlueZ HCI, not stock Android's proprietary `/dev/stpbt` HAL path: `bt_drv.ko` + `libbluetooth_mtk.so` — `bt_drv` is a different module and is not the `btmtk_wmt` interface). Stock Android Bluetooth HAL integration would require a BlueZ-based Android BT stack or HAL adaptation and is not provided by this script.
6. **`load-gps`**:
   - After common WMT: `insmod gps_drv.ko` (creates `/dev/stpgps` and `/dev/gps_emi`).

## Strict `rmmod` / `wmt_drv` safety rules

- **Never `rmmod -f`**: `rmmod` (and `insmod`) is **never** called with `-f`/`--force`. Forced removal skips module reference-count safety and can cause kernel use-after-free/panic.
- **`wmt_drv` is never `rmmod`ed**: unloading `wmt_drv` tears down WMT state and calls `kthread_stop` on WMT threads while STP / BTIF DMA interrupts or workqueues can be wedged, leaving the `rmmod` process stuck in **uninterruptible D-state (`kthread_stop` hang)**. Once a thread is in D-state it cannot be killed even with SIGKILL (`timeout -s 9` cannot reap it), and if left hung in kernel shutdown paths it can later block a clean `reboot()` during `device_shutdown()` (requiring a long-press PMIC power-off to recover).
- **Rule**: `wmt_drv` (and `mtk_btif_drv`) load once and stay resident for the entire boot. Radio power saving is done via `/dev/wmtWifi` `1`/`0` for Wi-Fi and clean open/close of the BT / GPS interfaces for BT/GPS — no module unload needed.
- **Failure rollback is narrow**: on failure, `connectivity-loader.sh` rolls back **only** non-core leaf modules (`wlan_drv_gen4m`, `btmtk_wmt`, `gps_drv`) that **this invocation** loaded (never modules that were already present in `/proc/modules` before the run, and never `wmt_drv`/`mtk_btif_drv`/`wmt_chrdev_wifi` when gen4m depends on it), using non-forced `rmmod` wrapped in a 20 s `timeout` when `timeout(1)` is available. A timed-out or `-EBUSY` `rmmod` is reported as a warning and left loaded — never forced.

## Firmware filenames (NAMES ONLY — no firmware files are included in this repo)

Place these files in `/vendor/firmware` (or your `$FIRMWARE_DIR`) — obtain them from your device's stock `vendor.img` (`/vendor/firmware/`):

| Filename | Needed for |
|---|---|
| `WMT_SOC.cfg` | WMT autolaunch configuration (requested synchronously by `wmt_conf` on `insmod wmt_drv.ko`; essential) |
| `soc1_0_patch_mcu_1_1_hdr.bin` | CONSYS MCU patch (WMT autolaunch / bring-up) |
| `soc1_0_ram_mcu_1_1_hdr.bin` | CONSYS MCU RAM patch (WMT bring-up) |
| `soc1_0_ram_wifi_1_1_hdr.bin` | Wi-Fi ROM patch (downloaded at Wi-Fi `func_on`) |
| `soc1_0_ram_bt_1_1_hdr.bin` | Bluetooth RAM patch (downloaded at BT `func_on`) |
| `WIFI_RAM_CODE_soc1_0_1_1.bin` | gen4m Wi-Fi runtime firmware (requested by `wlanProbe`) |
| `BT_FW.cfg` | Stock proprietary BT config (read by stock user-space `libbluetooth_mtk.so` on the proprietary STP path, not by kernel `btmtk_wmt`; harmless to keep alongside for completeness) |

Optional files you may see mentioned by `gen4m` (`wifi.cfg`, `wifi_sigma.cfg`, `EEPROM_*.bin`) are not present in stock `/vendor/firmware` and are safely skipped by `gen4m` (it uses chip eFuse calibration / default config). GPS uses internal ROM/firmware over WMT and does not request `MNL.bin` from the kernel in the non-generic-HAL build path (`mnld` in user space handles GPS data/configuration for Android location).
