# Connectivity, USB ADB, and Audio / UCM2 Notes — Redmi 9A (`dandelion`, MT6765)

Companion notes for the userspace tools, scripts, and UCM2 configuration in this directory set. Scope here: Wi-Fi / Bluetooth (BTMGMT + BlueZ) / GPS load and firmware behavior, USB FunctionFS ADB vs RNDIS, and ALSA routing / UCM2 (plus the optional stub-vendor-only audio HAL). Hardware/DT/power/thermal and camera chip matrix details belong to separate bring-up documentation.

Target baseline: Linux **7.3.8** mainline-derived tree (`drivers/staging/mtk-connectivity`, `musb-hdrc.0` UDC, `mt6765-mt6357` ASoC sound card) with LineageOS (`haretic` / KonstaKANG Lineage 24 UCM2-based audio), Arch Linux ARM / standard Linux userspace, or minimal initramfs shells.

---

## 1. Connectivity: modules, load order, firmware, and config flags

### 1.1 Why modules (`=m`) and strict load order

MT6765 connectivity is a single combined radio subsystem (**CONNSYS**, chip family `soc1_0`, chip id `0x6765`) managed by MediaTek's **WMT (Wireless Module Task)** stack. The kernel drivers come from `drivers/staging/mtk-connectivity` and are split into modules with explicit symbol dependencies:

| Order | Module (`insmod $MODULE_DIR/...`) | `modinfo depends` / linkage | What it provides | Device nodes / interfaces |
|---:|---|---|---|---|
| 1 | `mtk_btif_drv.ko` | none | Bluetooth Interface (`mediatek,btif` at `0x1100c000`) block + dedicated DMA used for STP packets between AP and CONSYS MCU. Must load **before** `wmt_drv` (unresolved `btif_*` symbols otherwise). | `/dev/btif` |
| 2 | `wmt_drv.ko` | `mtk_btif_drv` | WMT core, STP framing, CONSYS PMIC/clock/EMI power sequencing, `wmt_autolaunch` / `wmt_conf`, WMT function controller (`mtk_wcn_wmt_func_on`/`off` for Wi-Fi/BT/GPS). **Must stay resident.** | `/dev/wmtdetect`, and `/dev/stpwmt` once WMT launch succeeds |
| 3a | `wmt_chrdev_wifi.ko` | `wmt_drv` | Wi-Fi control character device; write `'1'`/`'0'` to trigger `mtk_wcn_wmt_func_on/off(WMTDRV_TYPE_WIFI)`. **Load before `wlan_drv_gen4m.ko`** (proven order on this build; `gen4m` `depends` includes `wmt_chrdev_wifi`). | `/dev/wmtWifi` |
| 3b | `wlan_drv_gen4m.ko` | `wmt_chrdev_wifi,wmt_drv` | `gen4m` cfg80211 Wi-Fi driver (`mediatek,wifi` AXI at `0x18000000`). `module_init` binds AXI probe and registers WMT callback (`hifAxiProbe`) — does **not** create `wlan0` until Wi-Fi RF is turned on. | `wlan0` (+ `p2p0`, `ap0`) and `phy0` only after `printf 1 > /dev/wmtWifi` |
| 4a | `btmtk_wmt.ko` | `wmt_drv` | Bluetooth **BlueZ HCI** driver over WMT STP (H:4 packets routed via STP BT queue). Registers `hci0` (`/sys/class/bluetooth/hci0`). Not the proprietary `/dev/stpbt` driver. | `/sys/class/bluetooth/hci0` |
| 4b | `gps_drv.ko` | `wmt_drv` | `stp_chrdev_gps.o` + `gps_emi.o` linked into one module. Creates `/dev/stpgps` and `/dev/gps_emi` (`device_create` in non-`MTK_GENERIC_HAL` branch, no DT `gps_emi` node required). | `/dev/stpgps`, `/dev/gps_emi` |

**`insmod` does not resolve dependencies**: Android's `insmod` (unlike `modprobe` with `modules.dep`) does not recursively load dependency modules. Always load in dependency order (or run `scripts/connectivity-loader.sh`, which checks `/proc/modules` and handles the order for you).

### 1.2 Verified load and RF-toggle sequence (hardware-tested on 6 GB MT6765 dandelion)

1. Set firmware search path **first**: write firmware directory to `/sys/module/firmware_class/parameters/path` (e.g. `printf '%s' "$FIRMWARE_DIR" > /sys/module/firmware_class/parameters/path`) before `insmod wmt_drv.ko`.
2. `insmod mtk_btif_drv.ko` -> `insmod wmt_drv.ko`. With `CONFIG_MTK_CONN_WMT_AUTOLAUNCH=y`, `wmt_drv` runs WMT launch synchronously during `module_init` (patch download + WMT initialization). **Important trap**: `wmt_detect_driver_init` returns `0` from `module_init` **even when `wmt_klaunch_start()` fails** (e.g. firmware missing), leaving only `/dev/wmtdetect` and no `/dev/stpwmt`. Therefore always wait (bounded, e.g. up to 15 s) for `/dev/stpwmt` to confirm WMT actually came up.
3. Wi-Fi:
   - `insmod wmt_chrdev_wifi.ko` then `insmod wlan_drv_gen4m.ko` (proven order: `wmt_chrdev_wifi` before `wlan_drv_gen4m`).
   - Bounded wait for `/dev/wmtWifi` to appear (**retry up to ~30 s** — `connectivity-loader.sh wifi-on` does `WMT_WIFI_TIMEOUT=30` before writing), then turn Wi-Fi RF on: `printf 1 > /dev/wmtWifi` (or `echo 1 > /dev/wmtWifi`).
      - Verified on hardware: WMT powers CONSYS on, downloads MCU/Wi-Fi patches, triggers `hifAxiProbe` -> `wlanProbe` -> Wi-Fi RAM firmware download, and registers **`wlan0`**, **`p2p0`**, and **`ap0`** network interfaces plus **`phy0`** (`/sys/class/ieee80211/phy0`).
      - After Wi-Fi RF is up: optional `setprop vendor.connsys.driver.ready yes` **if `setprop` exists** (signals Android vendor init properties for conn-related HALs; `connectivity-loader.sh` does this automatically when `setprop` is in `PATH` and sets `no` on `wifi-off`).
      - Bring the network interface link up (`ip link set wlan0 up`) before running `tools/wifi-scan` (`nl80211_scan`). Scan verified producing `BSS ... ssid="..." ... signal_dbm=...` and `WIFI_SCAN_PASS` when APs are visible.
    - Turn Wi-Fi RF off cleanly: `printf 0 > /dev/wmtWifi` -> calls `mtk_wcn_wmt_func_off` and logs **`WMT turn off WIFI success!`**. Modules remain loaded and resident, so toggling back on is just `printf 1 > /dev/wmtWifi` again (no unload/reload cycle needed).

Full upstream-equivalent Wi-Fi/BT/GPS load sequence is encapsulated in `scripts/connectivity-loader.sh`: `mtk_btif_drv` → `wmt_drv` (resident forever, **never `rmmod`**, **never `rmmod -f`**) → Wi-Fi (`wmt_chrdev_wifi` → `wlan_drv_gen4m` → `/dev/wmtWifi`), BT (`btmtk_wmt` → BTMGMT `bt_mgmt_set_addr`), GPS (`gps_drv` → `/dev/stpgps`).

### 1.3 The iron rule: `wmt_drv` is resident — never `rmmod` it (and never use `rmmod -f`)

- **`rmmod wmt_drv` hangs in D-state inside `kthread_stop`**: WMT spawns internal kernel threads (STP receiver / WMT core threads). During `rmmod` teardown, WMT stops those threads (`kthread_stop`). If STP receive / BTIF DMA IRQ / workqueue state has wedged or a thread is blocked in uninterruptible sleep, the thread doing `kthread_stop` gets stuck in **`TASK_UNINTERRUPTIBLE` (D-state)**.
- Why `D`-state matters so much: a D-state process cannot be killed by SIGKILL — `kill -9` or `timeout -s 9` has no immediate effect. And if a `rmmod` thread is left hung, a subsequent `reboot()` syscall runs `kernel_restart_prepare()` -> `device_shutdown()`, which can close `musb` (USB) **and then hang on later driver shutdown**, leaving USB dead and the reboot never reaching LK (only a long-press PMIC hard power-off recovers).
- Therefore:
  1. **Load `wmt_drv` once at bring-up and leave it resident for the entire boot** (same for `mtk_btif_drv`, which `wmt_drv` depends on).
  2. **Do power saving with RF on/off controls**, not module unload: Wi-Fi via `/dev/wmtWifi` `1`/`0`; BT via opening/closing `hci0` (or BlueZ `btmtk_wmt` open/close / `HCIDEVDOWN`); GPS via opening/closing `/dev/stpgps`.
  3. **Never use `rmmod -f` or `insmod -f`** — forcing removal ignores live references and causes kernel use-after-free panics.
  4. If non-core leaf modules must be removed on failure (`wlan_drv_gen4m`, `btmtk_wmt`, `gps_drv`), remove only ones **this invocation** inserted (never ones that were already loaded), with non-forced `rmmod` wrapped in `timeout`. If `rmmod` returns `EBUSY` or times out, leave the module loaded.

### 1.4 Firmware files and the `request_firmware` `-ENOENT` trap with custom PID 1

**Firmware files required (NAMES ONLY — proprietary firmware files are NOT bundled in this deliverable; extract them from the device's stock `/vendor/firmware/` in `super.img`/`vendor.img`):**

| Filename | Size (stock) | Who requests it and when |
|---|---:|---|
| `WMT_SOC.cfg` | 121 B | `wmt_conf` during `wmt_klaunch_start()` (`insmod wmt_drv.ko` with `AUTOLAUNCH=y` — synchronous). Essential; without it `/dev/stpwmt` never appears. |
| `soc1_0_patch_mcu_1_1_hdr.bin` | 26,638 B | CONSYS MCU patch (downloaded during WMT bring-up / patch sequence). |
| `soc1_0_ram_mcu_1_1_hdr.bin` | 104,704 B | CONSYS MCU RAM patch (downloaded during WMT bring-up). |
| `soc1_0_ram_wifi_1_1_hdr.bin` | 195,216 B | Wi-Fi ROM patch (downloaded by WMT at Wi-Fi `func_on`). |
| `soc1_0_ram_bt_1_1_hdr.bin` | 570,973 B | Bluetooth RAM patch (downloaded by WMT at BT `func_on` — e.g. `btmtk_wmt_open` / HCI setup). |
| `WIFI_RAM_CODE_soc1_0_1_1.bin` | 615,928 B | `gen4m` Wi-Fi runtime firmware (`request_firmware_direct` in `wlanProbe` during `hifAxiProbe`). |
| `BT_FW.cfg` | 410 B | Used by **stock user-space** `libbluetooth_mtk.so` on the proprietary STP path; kernel `btmtk_wmt` does **not** request it. Keep it in `/vendor/firmware` for completeness, not required for BlueZ HCI. |

Notes on other stock `/vendor/firmware` files:
- `soc3_0_*` files belong to another chip variant (`soc3_0`), not `soc1_0` (`0x6765`) — don't load them.
- `gen4m` optional configs `wifi.cfg` / `wifi_sigma.cfg` and external `EEPROM_*.bin` are absent in stock `/vendor/firmware` and cleanly skipped by `gen4m` (it falls back to default config and chip eFuse calibration). Its legacy `/data/nvram/APCFG/APRDEB/WIFI` `filp_open` paths in `platform.c` are inside `#if 0` — `gen4m` does not read or write `/data/nvram` here.
- GPS does not request `MNL.bin` from the kernel (the `request_firmware` block in `gps_emi.c` is `#if 0`); firmware/protocol handling beyond WMT power-on is handled by user space (`mnld` for full Android location).

#### Why `request_firmware` failed with `-ENOENT` (`-2`) even when files existed

Linux `request_firmware` (`kernel_read_file_from_path_initns` / firmware fallback loader) does **not** resolve `fw_path` against the calling process's current root (`chroot`/`pivot_root` mount namespace of `adbd` or your shell) — it resolves firmware paths against **`userspace_init_fs`** (the root filesystem context captured for PID 1's `init_fs` early in boot, i.e., the early initramfs `rootfs` mount, unless synced to PID 1's root).

When a custom PID 1 mounts `/` (or `pivot_root`s) onto `/data` (userdata) **over** the early `rootfs` so that user space sees a full root filesystem at `/`, `userspace_init_fs` can still point at the early `rootfs` mount (or vice versa when only an `fw_path` in the overmounted root is set without matching `userspace_init_fs` visibility). Result: `request_firmware` returns **`-ENOENT` (`-2`)** even though `ls` in your shell clearly shows the `.bin` file present.

**Reliable ways to avoid `-ENOENT`:**
1. **Explicit runtime firmware search parameter** (primary mechanism, no kernel patch needed):
   - Set `fw_path_para` via `/sys/module/firmware_class/parameters/path` (mode `0644` module parameter) to a directory containing all the firmware files (e.g. `printf '%s' "$FIRMWARE_DIR" > /sys/module/firmware_class/parameters/path`).
   - Also ensure files are physically present inside that directory **as seen by `userspace_init_fs`'s root mount namespace** (e.g., place them in `/vendor/firmware` on the real `/vendor` mount, and also in `/lib/firmware` of the `rootfs` initramfs if `userspace_init_fs` still points to early `rootfs` — or sync `userspace_init_fs` to PID 1's root as noted below).
   - Remember kernel default `fw_path[]` (`drivers/base/firmware_loader/main.c`) only searches `fw_path_para` plus `/lib/firmware/updates/<release>`, `/lib/firmware/updates`, `/lib/firmware/<release>`, `/lib/firmware` — **`/vendor/firmware` is not in default `fw_path` unless `fw_path_para` points to it.**
2. **Kernel bootarg alternative (built-in `firmware_class.path=` bootarg)**:
   - Pass `firmware_class.path=/path/to/fw` (comma-colon separated paths supported, e.g. `firmware_class.path=/vendor/firmware`) on the kernel command line. Setting `firmware_class.path` sets `fw_path_para` at boot so it's already correct before any module loads (and works for `wmt_drv` even if built-in early, though `/vendor` must still be mounted by the time initcall runs — another reason `=m` modules loaded after mounts are much safer).
3. **Kernel-side root-sync fix (already used in integrated kernel patchsets)**:
   - A small kernel patch that syncs `userspace_init_fs` to PID 1's real root (inside `kernel_read_file_from_path_initns` or during late `init` root setup, entering `init_fs` namespace) makes `request_firmware` look in PID 1's actual `/` rather than the stale early `rootfs` mount. This fixes `request_firmware` globally (including modules that hardcode absolute firmware paths), but setting `firmware_class.parameters/path` explicitly is still good defensive practice.
4. **Why `=m` modules loaded after mounts beat `=y` built-in for WMT**:
   - Built-in `wmt_drv` runs `device_initcall` (`module_init`) **before** Android's `init` mounts `/vendor` and before `/vendor/firmware` is accessible. If `WMT_SOC.cfg` isn't in initramfs `/lib/firmware` at that exact instant, `wmt_klaunch_start()` fails once, never retries, and `module_init` still returns 0 — leaving `/dev/wmtdetect` forever and never `/dev/stpwmt`.
   - With `CONFIG_MTK_CONN_WMT=m` loaded after `/vendor` and firmware paths are ready, autolaunch succeeds and `/dev/stpwmt` appears.

### 1.5 Kernel `.config` flags: what the reference `pr-haretic-android.config` enables/disables

Audited `MTK_CONN` and related config symbols in the reference `pr-haretic-android.config`:

Current state in that config:

```ini
CONFIG_BT_HCIBTUSB=y
CONFIG_BT_HCIUART=y
CONFIG_BT_MTK=y
CONFIG_BT_MTKUART=y
CONFIG_GNSS=y
CONFIG_GNSS_SERIAL=y
CONFIG_GNSS_MTK_SERIAL=y
CONFIG_CRC8=m
CONFIG_MTK_CONNECTIVITY=y
CONFIG_MTK_CONN_BTIF=m
CONFIG_MTK_CONN_WMT=m
CONFIG_MTK_CONN_WMT_AUTOLAUNCH=y
CONFIG_MTK_CONN_WLAN_CHRDEV=m
CONFIG_MTK_CONN_WLAN_GEN4M=m
# CONFIG_MTK_CONN_BT is not set
# CONFIG_MTK_CONN_GPS is not set
```

**What to turn on for Wi-Fi + BT + GPS via `insmod` modules (`Route A`, recommended):**

```ini
CONFIG_MTK_CONNECTIVITY=y
CONFIG_MTK_CONN_BTIF=m
CONFIG_MTK_CONN_WMT=m
CONFIG_MTK_CONN_WMT_AUTOLAUNCH=y
CONFIG_MTK_CONN_WLAN_CHRDEV=m
CONFIG_MTK_CONN_WLAN_GEN4M=m
CONFIG_MTK_CONN_BT=m        # <-- currently NOT set: enable as =m to build btmtk_wmt.ko
CONFIG_MTK_CONN_GPS=m       # <-- currently NOT set: enable as =m to build gps_drv.ko
```

Explanations:
- Only two symbols change relative to that reference config: `CONFIG_MTK_CONN_BT` -> `m` (builds `btmtk_wmt.ko`) and `CONFIG_MTK_CONN_GPS` -> `m` (builds `gps_drv.ko`). Wi-Fi (`BTIF`, `WMT`, `WLAN_CHRDEV`, `WLAN_GEN4M`) and `AUTOLAUNCH` are already enabled as `=m`/`=y` appropriately.
- With `CONFIG_MTK_CONN_WMT_AUTOLAUNCH=y`, `wmt_loader` / `wmt_launcher` / `stpwmt` user-space daemons are **not needed** — WMT patch download and launch run inside `wmt_drv.ko`. Without `AUTOLAUNCH` you would need the stock `wmt_launcher` user-space binary.
- `CONFIG_CRC8=m` (`=y` also fine): `crc8` is not needed by the connectivity drivers themselves (they do not import `crc8` symbols; `crc8` is used by some sound-card drivers). Keep it enabled or as module as your sound drivers require.
- `CONFIG_BT_MTK=y` / `CONFIG_BT_MTKUART=y` (mainline MediaTek HCI USB/UART drivers):
  - These bind USB Bluetooth (`usb` class) and 8250 UART (`serial`, `mediatek`/`mtk` serdev `compatible`) devices respectively. They **do not** bind `mediatek,btif` (`0x1100c000` is BTIF, not a standard 8250 UART — mainline `8250` does not match `"mediatek,btif"`), so they don't directly steal BTIF from `btmtk_wmt`.
  - They export some generic MediaTek firmware/protocol symbol names in mainline; `btmtk_wmt` / `gps_drv` in `drivers/staging/mtk-connectivity` were checked (`llvm-nm` `T/D/B` globals) and have no global symbol collisions with `BT_MTK`/`BT_MTKUART`. Keep `CONFIG_BT_HCIBTUSB`/`CONFIG_BT_HCIUART` enabled for USB/UART HCI adapters if desired, or disable them if unused to save memory.
- `CONFIG_GNSS_MTK_SERIAL=y` is `module_serdev_device_driver` (serdev on `8250` UART) — it only attaches to UART devices exposing serdev `compatible` matches, **not** to `mediatek,btif` and **not** to `/dev/stpgps` (GPS STP framing goes through `wmt_drv`, not raw UART serdev). So `gps_drv` and `GNSS_MTK_SERIAL` don't conflict here, though enabling `CONFIG_GNSS_MTK_SERIAL` is irrelevant for `gps_drv`.
- `CONFIG_USB_CONFIGFS_F_FS=y` and `CONFIG_USB_CONFIGFS_ACM=y` and `CONFIG_USB_CONFIGFS_RNDIS=y` are enabled (`CONFIG_USB_F_FS=y`, `CONFIG_USB_F_RNDIS=y`); `CONFIG_USB_GADGETFS` is not set (irrelevant to FunctionFS configfs, which uses `CONFIG_USB_F_FS`). `CONFIG_USB_MUSB_DUAL_ROLE=y` / `CONFIG_USB_MUSB_MEDIATEK=y` with `CONFIG_USB_MUSB_HOST`/`_GADGET` unset is the standard mainline dual-role configuration.
- ABI warning for `.ko` loading: `CONFIG_LOCKDEP`, `CONFIG_MODVERSIONS`, `CONFIG_MODULE_SIG`, `CONFIG_LTO_*` and `CONFIG_DEBUG_INFO` all affect module ABI / `vermagic` / `struct module` layout. Always compile `M=drivers/staging/mtk-connectivity` modules against the **exact build output directory (`O=...`) and `.config` of the kernel currently running on the phone** — `.ko` built on a non-lockdep build tree will not safely `insmod` into a lockdep kernel and vice versa.

---

## 2. Bluetooth (`btmtk_wmt` BlueZ HCI): standard BTMGMT bring-up, BDADDR quirk, and Android stack boundary

### 2.1 What is verified on hardware and why BTMGMT is the normal bring-up path

- **`btmtk_wmt.ko` brings `hci0` up via BlueZ**:
  - `module_init` registers `hci0` (`hdev->bus = HCI_UART`, manufacturer `70` = MediaTek, quirks `HCI_QUIRK_BROKEN_LOCAL_EXT_FEATURES_PAGE_2` and `HCI_QUIRK_NON_PERSISTENT_SETUP`).
  - `btmtk_wmt_open` powers on BT via `mtk_wcn_wmt_func_on(WMTDRV_TYPE_BT)`, downloads the **BT MCU/RAM patch** (`soc1_0_ram_bt_1_1_hdr.bin` via WMT) and calibration, switches STP into BlueZ raw H:4 mode (`mtk_wcn_stp_set_bluez(MTK_WCN_BOOL_FALSE)`), and registers STP BT callbacks. Dmesg logs **`BT function on (chip 0x6765 ...)`**.
  - `btmtk_wmt_setup` runs HCI setup (including `HCI_OP_READ_BD_ADDR`, logging `controller address ...`).
  - MCU patch download, calibration, and controller power-on are verified working on 6 GB dandelion.
- **Standard bring-up is BTMGMT (not HCI user channel and not manual `0xFC1A`)**:
  - `haretic`'s `btmtk_wmt` (commit `f2242087b7`, `drivers/staging/mtk-connectivity/bt/btmtk_wmt.c:430-438`) deliberately leaves the controller unconfigured when no valid BDADDR is programmed, with an explicit comment in the source:
    > *"The stock HAL programs the address from NVRAM on every power on. Without it, leave the controller unconfigured so that userspace (**btmgmt public-addr**, the mainline `set_bdaddr` service) sets one."*
  - So the intended mainline userspace flow is standard **BTMGMT (`btmgmt public-addr` / `bt_mgmt_set_addr`)**, then normal BlueZ (`hciconfig hci0 up` / `HCIDEVUP` / `bluetoothd`).

### 2.2 BDADDR placeholder quirk and the BTMGMT `SET_PUBLIC_ADDR` mechanism

- Out of reset without NVRAM MAC provisioning (stock Android injects the BDADDR from NVRAM in userspace on MTK), the controller reports MediaTek's ROM placeholder `BDADDR_MTK_CONSYS`, which HCI `Read_BD_ADDR` returns as little-endian bytes `01 63 76 46 00 00` — printed by standard tools as **`00:00:46:76:63:01`**.
- `btmtk_wmt_setup` detects `BDADDR_ANY` or `BDADDR_MTK_CONSYS` and sets **`HCI_QUIRK_INVALID_BDADDR`**. During `hci_dev_init_sync` (`net/bluetooth/hci_sync.c`), if `invalid_bdaddr` is set and `hdev->public_addr` is still `BDADDR_ANY`, `HCI_UNCONFIGURED` is set on `hdev`.
- While `HCI_UNCONFIGURED` is set:
  - Normal `HCIDEVUP` (`hci_dev_open` in `net/bluetooth/hci_core.c:457`) is rejected with **`-EOPNOTSUPP`** ("Devices that are marked as unconfigured can only be powered up as user channel").
  - Standard `hciconfig hci0 up`, BlueZ `bluetoothd`, etc. therefore refuse or treat the adapter as unconfigured.
- **How BTMGMT fixes it cleanly**:
  1. Open `socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI)` and `bind()` `struct sockaddr_hci { .hci_family = AF_BLUETOOTH, .hci_dev = 0xffff /* HCI_DEV_NONE */, .hci_channel = 3 /* HCI_CHANNEL_CONTROL */ }`. Run as root / `CAP_NET_ADMIN` (`hci_sock.c` marks sockets `HCI_SOCK_TRUSTED` only with `CAP_NET_ADMIN`, and both `READ_CONFIG_INFO` and `SET_PUBLIC_ADDR` require a trusted socket).
  2. Send `BTMGMT_CMD_READ_CONFIG_INFO` (`0x0037`, `len = 0`) with `id = hci_index` (`struct mgmt_hdr { __le16 opcode, index, len }`, 6 bytes packed). Response `BTMGMT_EV_CMD_COMPLETE` (`0x0001`) carries `ev.cmd` (`u16`, offset 6), `status` (`u8`, offset 8 = `0`), then `struct mgmt_rp_read_config_info { __le16 manufacturer; __le32 supported_options; __le32 missing_options; }` (10 bytes).
  3. Check `missing_options & BTMGMT_OPT_PUBLIC_ADDRESS` (`1 << 1` = `0x2`). When `btmtk_wmt` has an invalid default address, `missing_options` contains `0x2`.
  4. Send `BTMGMT_CMD_SET_PUBLIC_ADDR` (`0x0039`, `len = 6`) with the 6-byte BDADDR in **little-endian** order on the wire (`"22:67:65:00:00:42"` -> bytes `{0x42, 0x00, 0x00, 0x65, 0x67, 0x22}`). Verify `BTMGMT_EV_CMD_COMPLETE` with inner `cmd == 0x0039` and `status == 0` (the reply includes a 4-byte LE `missing_options` payload after `status`). Optionally re-check `READ_CONFIG_INFO` so `missing_options` no longer has `BTMGMT_OPT_PUBLIC_ADDRESS` — but treat `INVALID_INDEX` (`0x11`) / `BUSY` (`0x0a`) on that post-check as benign because `power_on` is already starting and sets `HCI_CONFIG` (and `hci_sock.c` rejects mgmt commands during `HCI_CONFIG` with `0x11`).
  5. Inside the kernel (`net/bluetooth/mgmt.c` `set_public_address`):
     - Stores `hdev->public_addr` via `bacpy(&cp->addr, ...)` / `bacpy(&hdev->public_addr, &ba)`.
     - Requires `hdev->set_bdaddr` (`btmtk_wmt.c:504` sets `hdev->set_bdaddr = btmtk_wmt_set_bdaddr`, which sends the vendor `0xFC1A` command to the controller). So `0xFC1A` is still what ultimately writes the chip — BTMGMT is simply the proper BlueZ API driving it!
     - Once `is_configured(hdev)` is true, clears **`HCI_UNCONFIGURED`**, sets `HCI_CONFIG` / `HCI_AUTO_OFF`, emits normal mgmt index events, and **queues `hdev->power_on` automatically**.
  - **Do not power on before `SET_PUBLIC_ADDR`**: `set_public_address` returns `MGMT_STATUS_REJECTED` (`0x0b`) if `hdev_is_powered(hdev)` is already true. On a fresh unconfigured controller, run `bt_mgmt_set_addr` **first** (do not run `hciconfig up` beforehand). Only send `HCIDEVUP` / `hciconfig up` *after* `BTMGMT_SET_BDADDR_PASS` (and even then it is mostly redundant because `set_public_address` already queues `power_on`).
  - **Transient `MGMT_STATUS_INVALID_INDEX` (`0x11`) and `BTMGMT_EV_UNCONF_INDEX_ADDED` (`0x001d`)**: `hci_sock.c:1694-1699` returns `INVALID_INDEX` (`0x11`) for any mgmt command targeting an `index != MGMT_INDEX_NONE` while `HCI_SETUP`, `HCI_CONFIG`, or `HCI_USER_CHANNEL` flags are set. Right after `insmod btmtk_wmt.ko` (or during auto power-on retries) initial setup can still be running. A robust BTMGMT setter handles `BTMGMT_EV_UNCONF_INDEX_ADDED` by re-querying `READ_CONFIG_INFO` and retries transient `0x11`/`BUSY` (`0x0a`) after a short sleep. `tools/bt-mgmt-set-addr/bt_mgmt_set_addr.c` implements all of this in a single static no-libc AArch64 binary.
  - **Address selection & non-persistence**:
    - Use a locally administered unicast MAC (`0x02` local bit set, `0x01` multicast bit clear in the **first displayed octet** — e.g. `0x22` = binary `00100010`), default **`22:67:65:00:00:42`**, or derive deterministically from eMMC CID (`BT_BDADDR=auto` hashes `/sys/block/mmcblk0/device/cid` with FNV-1a — raw CID and phone serial are never printed or hardcoded, and the derived first octet is masked to `0x20..0x3e` with local bit set and multicast bit clear).
    - Address is **RAM-only / non-persistent across cold boots**: it is not written to NVRAM/eFuse. However, once `hdev->public_addr` is set in the kernel, `btmtk_wmt` has `HCI_QUIRK_NON_PERSISTENT_SETUP` and `hci_sync.c` (`hci_dev_setup_sync` and `hci_dev_init_sync`) re-calls `hdev->set_bdaddr(hdev, &hdev->public_addr)` on every subsequent open — so turning BT off and back on within the same boot restores the address automatically. After a full module reload / cold boot, run `connectivity-loader.sh load-bt` (or `bt_mgmt_set_addr`) again.

### 2.3 `HCIDEVUP` socket rules and the diagnostic HCI user-channel tool

1. **`HCIDEVUP` ioctl must be called on a `HCI_CHANNEL_RAW` socket**:
   - `net/bluetooth/hci_sock.c` `hci_sock_ioctl` dispatches ioctls by channel: on sockets bound to `HCI_CHANNEL_USER` or `HCI_CHANNEL_CONTROL`, `HCIDEVUP` is rejected with **`-EBADFD`**.
   - An **unbound** `socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI)` defaults to `HCI_CHANNEL_RAW`. Call `ioctl(fd, HCIDEVUP /* 0x400448c9 */, dev_index)` passing the integer device index **directly as `arg`** (`return hci_dev_open(arg);` in `hci_sock.c:1139` — not a pointer to an `int`).
   - After `bt_mgmt_set_addr` passes, `hciconfig hci0 up` (if BlueZ tools exist) and `HCIDEVUP` work normally because `HCI_UNCONFIGURED` has been cleared (`bt_mgmt_set_addr ... --up` issues this ioctl for you).
2. **`bt_hci_user_test` is a diagnostic / experimental tool only** (`tools/bt-hci-test/`):
   - It binds `HCI_CHANNEL_USER` (`channel = 1`) and writes BDADDR directly via raw vendor `0xFC1A`. It is kept in the repo to verify low-level HCI command flow, WMT BT power-on (`BT function on`), and BDADDR read/write/readback without depending on BlueZ mgmt daemons.
   - Its documented kernel timing rules still hold for user-channel testing: `bind(HCI_CHANNEL_USER)` returns `-EBUSY` while `HCI_INIT` / `HCI_SETUP` / `HCI_CONFIG` (or `HCI_UP` without `HCI_AUTO_OFF`) is set (`hci_sock.c:1309-1317`), so retry `bind()` at 500 ms intervals; and `HCIDEVUP` ioctl on the user-channel socket returns `-EBADFD` (use a separate raw socket — and note user-channel bind itself already opened `hdev`, making `HCIDEVUP` return `-EALREADY`/`-EISCONN` depending on state).
   - While bound, the user channel detaches `hciX` from BlueZ management (`mgmt_index_removed`); it is **not** suitable for running normal `bluetoothd` / `bluetoothctl` workflows. Do not use it as the default bring-up step.

### 2.4 BlueZ vs Android Bluetooth stack integration (not the same thing)

- **Proven today**: kernel `btmtk_wmt` + BlueZ **HCI layer** (`AF_BLUETOOTH` sockets, `HCIDEVUP` raw ioctl, `bt_hci_user_test` low-level verification) and standard **BTMGMT** interface (`bt_mgmt_set_addr` built and ELF/protocol-verified offline; live hardware run of the BTMGMT flow to be recorded by lead after `#216`).
- **Not integrated yet**: Android Settings Bluetooth switch / Android `bluetooth` service on a Redroid/stock vendor image.
  - Stock Redmi 9A vendor Bluetooth uses MediaTek's **proprietary STP BT stack**: kernel module **`bt_drv.ko`** (`/dev/stpbt`) + vendor libs `libbluetooth_mtk.so` (`/dev/stpbt`, `/vendor/firmware/BT_FW.cfg`) and `bt-impl-mediatek.so` (`android.hardware.bluetooth@1.0-service-mediatek`). That kernel `bt_drv.ko` is **not** in `drivers/staging/mtk-connectivity` (which builds `btmtk_wmt.ko` instead), and `btmtk_wmt` explicitly runs in `bluez=TRUE` STP H:4 mode rather than MediaTek's proprietary STP command/ACL framing expected by `libbluetooth_mtk.so`.
  - `scripts/connectivity-loader.sh load-bt` explicitly brings up the **standard BlueZ `hci0`** stack; stock Android's `/dev/stpbt` proprietary stack is **out of scope** for it.
  - To make Android Bluetooth UI work on 7.3.8 you must choose one of:
    1. Run a **BlueZ-based Bluetooth stack** (BlueZ `bluetoothd` + Android BlueZ adapter integration / `bluetooth.default.so` BlueZ port where supported by the Android version), calling `bt_mgmt_set_addr` (`btmgmt public-addr`) to provision BDADDR before adapter enable; or
    2. Adapt the MediaTek Android HAL to talk **BlueZ mgmt + raw HCI** (or HCI user channel — note `btmtk_wmt` sets `HCI_QUIRK_NON_PERSISTENT_SETUP` specifically so `setup` re-runs and `set_bdaddr` re-applies `public_addr` on every open, which supports Android's user-channel-style HAL opens too); or
    3. Port the legacy 4.19 `bt_drv` driver — larger and harder than using the already-working `btmtk_wmt` BlueZ path.

---

## 3. GPS (`gps_drv` + `/dev/stpgps`): verified behavior and location stack boundaries

- **Load**: after common WMT (`mtk_btif_drv` + `wmt_drv`, `/dev/stpwmt` present), `insmod gps_drv.ko` creates **`/dev/stpgps`** and **`/dev/gps_emi`** (`depends: wmt_drv`). No extra DT `gps_emi` node is required (non-`MTK_GENERIC_HAL` code calls `class_create` + `device_create` directly).
- **Verified on hardware**:
  - Opening `/dev/stpgps` (`O_RDWR|O_NONBLOCK`) triggers `GPS_open` -> `mtk_wcn_wmt_func_on(WMTDRV_TYPE_GPS)` which powers on GPS through WMT and drives the external GPS LNA GPIO (**GPIO 91**, via `consys` DT `pinctrl-names` `"gps_lna_state_init"`, `"gps_lna_state_oh"`, `"gps_lna_state_ol"` with `pinmux = <0x5b00>`).
  - Verified in dmesg: **`WMT turn on GPS OK`** and on close **`WMT turn off GPS OK`**. The `conn_test_helper` / `test` helper open/sleep/close check completed cleanly and reported **`GPS_TEST_PASS`**.
- **Important PID 1 caveat in `stp_chrdev_gps.c`**: `GPS_close` has an explicit special case `if (current->pid == 1) return 0;` — if PID 1 opens and closes `/dev/stpgps`, it does **not** call `wmt_func_off` (and leaks state). Always run GPS tests and NMEA readers from a normal non-PID-1 child process, and prefer bounded waits.
- **NMEA stream output vs. power-on**:
  - `tools/gps-nmea/gps_nmea_test` opens `/dev/stpgps` for ~10 s and prints whatever NMEA bytes arrive plus `GPS_STREAM_SUMMARY total_bytes=... data_reads=...` and `GPS_STREAM_PASS` (if `total_bytes > 0`) or `GPS_STREAM_EMPTY` (exit `2`).
  - Whether NMEA (`$GPGSV` satellite view, `$GPGGA` fix data, `$GPRMC`, etc.) flows within 10 s depends on **sky visibility and cold-start TTFF**: indoors or under heavy attenuation, you can see GSV/GGA fragments or 0 bytes in 10 s even when the hardware power path is 100% working. NMEA presence/absence is an environment/sky-view observation; `WMT turn on/off GPS OK` is the deterministic power-path proof.
- **Android location (`LocationManager`) integration**: requires MediaTek's proprietary GNSS daemon **`mnld`** (`/vendor/bin/mnld`, 32-bit bionic binary) plus `libmnl.so` and `/vendor/etc/MNL_Config.xml`, together with a compatible GNSS HIDL HAL (`android.hardware.gnss@2.1-service-mediatek` / `gps.default.so`) and SELinux domain rules. `mnld` communicates over `/dev/gps_emi` (and STP GPS channels) and `/data/vendor/gps/...`. None of that proprietary daemon/HAL plumbing is started by our scripts.

---

## 4. USB ADB: FunctionFS (`ffs.adb`) vs RNDIS, resilience invariants, and MUSB caveats

### 4.1 Two different USB approaches seen on dandelion

- Reference 2 GB board's Android flow uses legacy `g_ether` / `adb` gadget drivers on `musb-hdrc.0` (`USB gadget` legacy module path).
- On our **configfs** composite gadget setup on `musb-hdrc.0` (`CONFIG_USB_CONFIGFS=y`, `CONFIG_USB_CONFIGFS_ACM=y`, `CONFIG_USB_CONFIGFS_F_FS=y`):
  - **Dual ACM (`acm.usb0` + `acm.usb1`) + FunctionFS `ffs.adb`** gives native USB ADB with **~45 MB/s `adb push`** (measured on hardware), `adb pull`, `adb shell`, `forward`/`reverse`, `adb root`/`unroot`, and hotplug recovery — with **no TCP/IP network stack needed** and **no RNDIS/NDIS Windows driver needed**.
  - **RNDIS (`f_rndis` via `USB_CONFIGFS_RNDIS`) hit Windows Code 10** (`0xc0000001`, `STATUS_UNSUCCESSFUL` device start failure in Windows `usbrndis6` / RNDIS driver):
    - Suspected causes: hardcoded `bDataInterface` (`bDataInterface = 1` baked into `f_rndis.c` descriptors while in a composite config the CDC data interface index is not 1 when ACM functions come first) and missing Microsoft OS 1.0 Compatible ID / RNDIS compat descriptors (Windows RNDIS driver matching expects specific MS OS 1.0 compat / interface association behavior in composite layouts).
    - **Caveat**: this root cause is **suspected, not proven sole cause** — at the time RNDIS also showed endpoint anomalies. It is an open item; FunctionFS ADB avoids RNDIS entirely and works reliably without Microsoft RNDIS drivers.

### 4.2 Why FunctionFS ADB needs a careful supervisor (kernel failure modes)

1. **Binding UDC with unready FunctionFS leaks `ep->claimed` permanently for that pool**:
   - `ffs.adb` only has endpoint descriptors once `adbd` has opened `/dev/usb-ffs/adb/ep0` and written the descriptor and string blobs (`F/ready` becomes `1`, epfiles `ep1`/`ep2` created).
   - If you `ln -s functions/ffs.adb configs/c.1/ffs.adb` and write the UDC name to `G/UDC` **before** FFS descriptors are ready, `composite` tries `ffs_do_functionfs_bind`. During bind, `usb_ep_autoconfig_ss()` claims endpoints from the UDC's `gadget->ep_list` and immediately sets **`ep->claimed = true`** (`drivers/usb/gadget/epautoconf.c:112`) and assigns `bEndpointAddress`.
   - When bind then fails with **`-ENODEV`** (descriptors not ready), endpoint autoconfig cleanup does not run the normal composite unbind teardown cleanly — leaving **`ep->claimed` stuck at `true`** in the gadget endpoint pool. On subsequent `bind` attempts `usb_gadget_ep_match_desc` skips every `ep->claimed` endpoint (`drivers/usb/gadget/udc/core.c:1045`: `if (ep->claimed) return 0;`), so FFS (or later functions in the composite) can never get endpoints — **USB breaks until controller unbind/reboot clears the pool**.
   - **Rule**: never bind UDC while `ffs.adb` is linked unless **all** readiness checks hold (`F/ready == 1`, `ep0`, `ep1`, `ep2` present, `init.svc.adbd == running`, `sys.usb.ffs.ready == 1`).
2. **Never touch configfs symlinks or `rmdir` while UDC is bound**:
   - configfs composite code forbids changing the configuration's function set while a UDC is bound (returns `-EBUSY` or corrupts state). Always `echo "" > "$G/UDC"` (write **empty newline**; configfs `udc_store` strips trailing `\n` and treats empty string as unbind — **never write `"none"`**, which configfs looks up as a literal UDC name and fails with `-ENODEV`) and verify `UDC` reads back empty before `ln`/`rm`/`rmdir`.
3. **Never give up permanently on transient failures**:
   - Earlier scripts exited on the first failed attach. Their `exit` trap restored dual ACM (causing a `ttyGS0` hangup) and then exited permanently, leaving the phone with neither USB ADB nor a working `ttyGS0` shell. The resilient supervisor keeps retrying forever (unless signaled or preflight rejects kernel), backs off **5 s → 10 s → 15 s … capped at 30 s**, and binds **fallback dual ACM while UDC is unbound and `ffs.adb` unlinked before each backoff sleep**, so USB is never left permanently unbound.
4. **Do not fight `init` restarting `adbd`**:
   - Android `init` has its own `service adbd` restart policy (`oneshot` disabled, `restart` on exit / property triggers). When `adbd` restarts or drops descriptors, **wait a 15 s grace window** for `init` to bring it back and repopulate FFS descriptors before calling `setprop ctl.stop adbd` / `setprop ctl.start adbd`. Racing `init` with `ctl.stop` within that window kills the just-restarted `adbd` and creates a restart loop.
5. **Fast rebind shortcut**: if UDC became unbound but FFS descriptors are still valid (`ready` true and `ffs.adb` symlink intact), just ensure unbound -> `layout` check -> rebind UDC without restarting `adbd`.

### 4.3 `adbd` restart, `no_disconnect`, and `ffs_closed` gadget auto-unregister

From reading `drivers/usb/gadget/function/f_fs.c` and `u_fs.h` in this kernel tree:

- Mount option `no_disconnect` defaults to **false (`0`)** (`u_fs.h`: `data->no_disconnect` initialized from mount params, default false).
- When `adbd` exits or closes all its FunctionFS files (`ffs_data_closed`), with `no_disconnect=0`:
  - `ffs->state` transitions to **`FFS_CLOSING`** and `ffs_data_reset(ffs)` runs (endpoint files destroyed, state reset so a subsequent open starts fresh).
  - `ffs_closed(ffs)` clears `desc_ready` (`ffs_obj->desc_ready = false`) and, when `FFS_FL_BOUND` is set, calls **`unregister_gadget_item(ci)`** (`f_fs.c:4512-4513`):
    ```c
    if (test_bit(FFS_FL_BOUND, &ffs->flags))
        unregister_gadget_item(ci);
    ```
    In a **legacy** FunctionFS gadget (`g_ffs.c`), `ffs_obj->ffs_closed_callback` is `functionfs_closed_callback`, which triggers **gadget auto-unregister** on `adbd` closing FunctionFS — i.e., `adbd` crashing/restarting causes the gadget to unregister from UDC and disconnect from the USB host.
    In a **configfs** composite gadget (`configfs.c`), the functionfs instance is part of the composite gadget tree (not legacy `g_ffs`), so `ffs_closed` still clears `desc_ready` and resets FFS state (and on legacy/gadget contexts calls `unregister_gadget_item(ci)` for the owning gadget item); either way the host sees USB disconnect / re-enumeration when UDC is unbound/rebound and **all endpoints are torn down until `adbd` reopens `ep0` and writes descriptors again**.
- With **`no_disconnect=1`** (mount option `-o no_disconnect=1`, which stock Android `init.usb.rc` uses on `/dev/usb-ffs/adb`): `ffs_data_closed` instead sets `ffs->state = FFS_DEACTIVATED` — it **destroys `epfiles` (`ep1`/`ep2` disappear from the mountpoint)** and stalls setup requests while keeping the function linked in the gadget, until the filesystem is unmounted or `ep0` is reopened (`u_fs.h` comment). This avoids full USB bus detach for co-functions (`mtp`, etc.) but still means `ep1`/`ep2` vanish while `adbd` restarts — another reason checking `[ -e "$D/ep1" ] && [ -e "$D/ep2" ]` in `ready()` is mandatory.

### 4.4 Critical MUSB side-effect: composite rebind kills already-open `ttyGS0` (`hung_up_tty_fops`)

On MediaTek **MUSB** (`musb-hdrc`), gadget UDC unbind/rebind brings down and re-initializes all ACM function endpoints. For ACM serial ports (`ttyGS0`, `ttyGS1`), disconnect triggers the kernel serial core's **`tty_hangup()`**:

- `tty_hangup` replaces `tty->f_op` with **`hung_up_tty_fops`** on the tty structure and wakes up all readers with `0` (EOF) / hangup. Every **existing open file descriptor** referring to that `struct tty_struct` — including **PID 1's (`init`'s) open file descriptor for `/dev/ttyGS0`** from a serial console started at boot before USB was bound — now points to `hung_up_tty_fops` **forever**.
- `hung_up_tty_fops` cannot be re-opened or "un-hung" on that file description: `read()` on the old fd returns `0` immediately forever, and writes return `-EIO`. Even if USB comes back and enumerates a brand-new `ttyGS0`, PID 1's old fd is permanently dead.
- **Hardware bring-up consequence**:
  - Do **not** run an `init` console service (`console=/dev/ttyGS0` or `service console /system/bin/sh ... /dev/ttyGS0`) on `ttyGS0` before or alongside USB gadget rebinds on MUSB. After the first composite rebind, PID 1's serial shell stops reading input forever (and if configured `respawn`, PID 1 will spin respawning or hang).
  - Use UART (`ttyS0` on `0x11002000` UART0) for serial console, and use **FunctionFS ADB** for interactive shell and file transfer. If you do keep an ACM shell for emergencies, open it **after** USB stabilizes (and never rely on it surviving a UDC rebind).

For full usage, parameters (`FFS_GADGET_NAME`, `FFS_CONFIG_NAME`, `FFS_MOUNT_DIR`, `EXPECTED_KERNEL_RELEASE`, `REQUIRE_PREEMPT`, etc.), and test results, see `scripts/README-usb-adb.md` and `VERIFICATION.md`.

---

## 5. Audio: ALSA UCM2 (default for LineageOS and Linux), `alsa_tool` routes, and optional stub-vendor HAL

### 5.0 Recommended default audio userspace: UCM2 (`configs/ucm2/`) — do NOT ship a replacement HAL by default

- **Why standard UCM2 is the upstream/PR default**: both `haretic` (e.g. Rabbit r1 LineageOS 24 device tree) and `meowchik69/lineageos24-dandelion-mainline` (based on KonstaKANG's Raspberry Pi 4 LineageOS 24) already build and ship **Lineage's AID L audio HAL plus ALSA UCM2** (`libtinyalsa` + `alsa-lib` UCM). Installing a custom replacement `audio.primary.default.so` over their working Lineage HAL would **conflict with and break their audio stack**.
- **What this deliverable provides by default**: standard `Syntax 4` **UCM2** files in `configs/ucm2/` (zero C code, works identically with Lineage's UCM-aware HAL, `alsaucm` on Arch Linux ARM, and alsa-lib clients):
  - `configs/ucm2/conf.d/mt6765-mt6357/dandelion.conf` — matches sound card driver name **`mt6765-mt6357`** (`.name` / `.driver_name` in `mt6765-mt6357.c`). Live card ID on dandelion is **`xiaomidandelion`** (`/proc/asound/cards`: `0 [xiaomidandelion]: mt6765-mt6357 - xiaomi-dandelion`), so `hw:${CardId},0` resolves to `hw:xiaomidandelion,0`.
  - `configs/ucm2/Dandelion/HiFi.conf` — `HiFi` verb with `SectionDevice."Speaker"`, `SectionDevice."Mic"`, and optional `SectionDevice."Headphones"`.
- **BootSequence (AFE interconnects + safe initial values)**:
  - Opens all four required AFE DAPM interconnects immediately: `'ADDA_DL_CH1 DL1_CH1' on`, `'ADDA_DL_CH2 DL1_CH2' on`, `'UL1_CH1 ADDA_UL_CH1' on`, `'UL1_CH2 ADDA_UL_CH2' on` — this directly eliminates the `ASoC: no backend DAIs enabled for Playback_1` / `-EINVAL` failure mode.
  - Sets safe idle states before any device is enabled (`Headphone Left/Right Source Open`, `Headphone Switch off`, `Line Out Source Open`, `Speaker Switch off`, `Main Mic Switch off`) plus verified defaults `Lineout Volume 8`, `Headphone Volume 8`, `Mic Type Mux ACC`, `PGA L Mux AIN0`, `Mic Volume 3`.
- **Device values and sequencing**:
  - `Speaker`: `PlaybackPCM "hw:${CardId},0"`, `PlaybackChannels 2` (`Playback_1` = DAI link index 0 = `pcmC0D0p`, 48 kHz stereo verified); `EnableSequence` sets `Lineout Volume 8`, `Line Out Source Playback` (enum index 2 — index 0 is `Open`!), `Speaker Switch on`; `DisableSequence` switches off and back to `Open`. `PlaybackMixerElem "Lineout"`, `PlaybackPriority 100`.
  - `Mic`: `CapturePCM "hw:${CardId},2"`, `CaptureChannels 2` (`Capture_1` = DAI link index 2 = `pcmC0D2c` / UL1 capture; **`CaptureChannels 2` is the exact live-verified hardware format at 48 kHz S16_LE**, while `mt6765-afe-pcm.c` `channels_min=1` also permits 1ch opens at the driver level — clients downmix 2ch → mono). `EnableSequence` sets `Mic Type Mux ACC`, `PGA L Mux AIN0`, `Mic Volume 3`, `Main Mic Switch on`. `CaptureMixerElem "Mic"`, `CapturePriority 100`.
  - `Headphones` (optional manual route): `PlaybackPCM "hw:${CardId},0"`, `PlaybackChannels 2`; `EnableSequence` mutes speaker first (`Speaker Switch off`), sets `Headphone Volume 8`, `Headphone Left Source DAC`, `Headphone Right Source DAC` (capital `S` in `Source`; enum index 2), `Headphone Switch on`. `PlaybackPriority 50` (speaker priority 100 is default; switch explicitly via `alsaucm -c xiaomidandelion set _verb HiFi set _swadev Headphones`).
  - **Volume range notes**: `Lineout Volume` is `0..18` (`MT6357_AUD_LO_GAIN_MAX = 0x12` = 18; TLV `playback_tlv = DECLARE_TLV_DB_SCALE(-1000, 100, 0)` gives `-10 dB` base, `1 dB`/step — so index 8 is `-2 dB` nominal TLV, index 10 is `0 dB`, index 18 is `+8 dB`; `8` was live-verified at comfortable level on dandelion's GPIO 153 amp). `Mic Volume` is `0..4` (`MT6357_AUDPREAMPLGAIN_MAX = 4`, `0..24 dB` in 6 dB steps; `3` = `18 dB` verified).
  - **Jack switching under UCM**: `mt6357.c` registers **no `Jack` kcontrol** — `mt6357-accdet` reports `HEADPHONE=1` / `MICROPHONE=1` via **extcon** (`/sys/class/extcon/extcon0/state`). Lineage's UCM-aware HAL (or PulseAudio/PipeWire) or userspace policy uses extcon to switch between `Speaker` and `Headphones`.
- **Installation paths**: Arch Linux ARM / distro: `/usr/share/alsa/ucm2/{conf.d/mt6765-mt6357/dandelion.conf, Dandelion/HiFi.conf}`. LineageOS (`haretic` style): vendor UCM2 dir (e.g. `/vendor/etc/alsa/ucm2/...`, matching `haretic` r1's `audio.mk` `$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/...` layout — confirm exact UCM search dir in the device's `audio.mk`).

### 5.1 Hardware-verified ALSA-level status

On 6 GB Redmi 9A (`dandelion`, MT6765 AFE + MT6357 codec/PMIC) running Linux 7.3.8 with `mt6765-mt6357` sound card (`card 0`):

- **Speaker + GPIO 153 amplifier + main microphone verified acoustically**:
  - External speaker amplifier is driven by **GPIO 153** (DT aux device compatible `gpio-audio-amp-mono` / `simple-amplifier`, wired between codec `Line out` and board `Speaker` pin, enabled via `Speaker Switch` DAPM pin switch).
  - **Do NOT load `aw87390`** (`insmod aw87390`): this Redmi 9A board does **not** have an AW87390 I2C amplifier (stock 4.19 DTS is a multi-SKU template with several mutually exclusive amp/charger candidates `status="okay"`). The speaker amp is purely GPIO 153.
  - **Main mic** path: on-board analog mic wired to `AIN0` with `MICBIAS0` (`Mic Type Mux = ACC`, `PGA L Mux = AIN0`, `Main Mic Switch = 1`).
  - **Acoustic loopback result**: with speaker and mic routes both configured and AFE interconnect switches enabled, playing a **1 kHz sine wave** (`alsa_tool play 0 48000 2 4 1000`) while capturing on `pcmC0D2c` (`alsa_tool rec 2 48000 2 2 ...`) produced captured audio with **`p1k_ratio = 0.9922`** — **99.22% of signal energy at 1 kHz**, proving real acoustic playback from speaker and real capture through the mic (not digital loopback).
- **Headphones manual route verified**: with `Headphone Volume = 8`, `Headphone Left Source = DAC` / `Headphone Right Source = DAC` (enum index 2), and `Headphone Switch = 1` (plus speaker muted `Speaker Switch = 0` and AFE DL interconnects enabled), `pcmC0D0p` routes stereo DAC (`DACL`/`DACR`) to the 3.5 mm headphones.

### 5.2 Critical mixer lesson: AFE DAPM interconnects vs codec path controls

`mt6765-mt6357` has two distinct layers of mixer switches that must both be enabled:

1. **AFE interconnect DAPM switches** (machine/FE DAI routing in ASoC):
   - Playback FE (`DL1`, FE link `Playback_1`) → codec ADDA backend:
     - `ADDA_DL_CH1 DL1_CH1` = `1` (`numid` 23)
     - `ADDA_DL_CH2 DL1_CH2` = `1` (`numid` 28)
   - Codec ADDA uplink → capture FE (`UL1`):
     - `UL1_CH1 ADDA_UL_CH1` = `1` (`numid` 1)
     - `UL1_CH2 ADDA_UL_CH2` = `1` (`numid` 2)
2. **Codec path switches / muxes** (`mt6357.c` — analog routing to pins/mic):
   - `Lineout Volume` (`numid` 37, integer 2ch), `Line Out Source` (`numid` 47, enum: 0=`Open`, 1=`DACR`, **2=`Playback`**, 3=`Test mode`), `Speaker Switch` (`numid` 40, boolean)
   - `Mic Type Mux` (`numid` 45, enum: 0=`Idle`, **1=`ACC`** — live `alsa_tool list` confirms name `Mic Type Mux`, DAPM widget name in `mt6357.c`), `PGA L Mux` (`numid` 43, enum: 0=`None`, **1=`AIN0`**), `Mic Volume` (`numid` 39, integer 2ch), `Main Mic Switch` (`numid` 42, boolean)
   - `Headphone Volume` (`numid` 35), `Headphone Right Source` (`numid` 49, enum: 0=`Open`, 1=`Line Out`, **2=`DAC`**, 3=`Handset`), `Headphone Left Source` (`numid` 50, same map), `Headphone Switch` (`numid` 41). (Exact kernel names have capital **`S`** in `Source`; `audio_hw.c` also tries lowercase `source` fallback names.)

**What happens if you skip the AFE interconnect switches:**
Opening/configuring PCM fails with **`errno=22 (EINVAL)`**, and dmesg logs:
```text
ASoC: no backend DAIs enabled for Playback_1, possibly missing ALSA mixer-based routing or UCM profile
```
Because ASoC's DAPM routes backend DAIs (`ADDA`) to front-end PCM DAIs (`Playback_1` / `DL1`) **through those exact AFE interconnect mixer kcontrols**: if `ADDA_DL_CH1 DL1_CH1` and `ADDA_DL_CH2 DL1_CH2` are `0`, the backend ADDA DAI has zero active DAPM paths when FE `hw_params`/`open` checks backend DAIs, so ASoC refuses with `-EINVAL`. Enabling codec muxes (`Line Out Source`, `Speaker Switch`) alone only connects DAC -> pin — it does **not** connect FE PCM -> ADDA.

### 5.3 Exact live-verified ALSA mixer settings summary

| Route | Device | Mixer settings (control name = value) |
|---|---|---|
| Speaker | `pcmC0D0p` (48 kHz stereo) | `ADDA_DL_CH1 DL1_CH1`=1; `ADDA_DL_CH2 DL1_CH2`=1; `Lineout Volume`=`8,8`; `Line Out Source`=`Playback` (enum **2**; 0 is `Open` = off!); `Speaker Switch`=1 |
| Main mic | `pcmC0D2c` (48 kHz, 2ch HW) | `UL1_CH1 ADDA_UL_CH1`=1; `UL1_CH2 ADDA_UL_CH2`=1; `Mic Type Mux`=`ACC` (enum **1**); `PGA L Mux`=`AIN0` (enum **1**); `Mic Volume`=`3,3`; `Main Mic Switch`=1 |
| Headphones | `pcmC0D0p` (48 kHz stereo) | `ADDA_DL_CH1 DL1_CH1`=1; `ADDA_DL_CH2 DL1_CH2`=1; `Speaker Switch`=0 (mute speaker); `Headphone Volume`=`8`; `Headphone Left Source`=`DAC` (enum **2**); `Headphone Right Source`=`DAC` (enum **2**); `Headphone Switch`=1 |

Enable the mixer route **before** opening/configuring PCM (setting AFE interconnect switches *after* `pcm_open`/`hw_params` on a stopped path caused `no backend DAIs enabled` during bring-up).

See `tools/alsa-tool/README.md` for exact `alsa_tool` commands and `numid` values from live `alsa_tool list` on this board (prefer control names when scripting).

### 5.4 Optional legacy HAL for Redroid / stub vendors ONLY: `optional/redroid-stub-hal-audio/`

> **STRICT SCOPE**: `optional/redroid-stub-hal-audio/` (`DandelionAudioHAL`) is **NOT part of the default build or install flow** and **must NEVER overwrite a LineageOS audio HAL**. It is only for environments such as certain Redroid / minimal AOSP vendor images where `/vendor/lib/hw/audio.primary.*.so` (and `lib64`) are non-functional **AOSP stub** libraries (~**8016** / **11408** bytes) and no LineageOS audio HAL exists. On LineageOS (`haretic` / KonstaKANG `lineageos24-dandelion-mainline`) or normal AOSP vendor builds, use `configs/ucm2/` with the vendor's existing HAL.

- **Form factor**: pure C legacy `audio_hw_device_t` HAL module compiled as `audio.primary.default.so` (and byte-identical `audio.primary.redroid.so`) for **`armv7a-linux-androideabi29`** (ELF32 `EM_ARM`, `SONAME = audio.primary.default.so`). Source-only deliverable under `optional/` (no binaries included); build manually with Android NDK via `ANDROID_NDK_HOME` (`optional/redroid-stub-hal-audio/build_hal.sh` / `build_hal.py`) if targeting a stub-only environment.
- **Why 32-bit ARM**: on this Redroid/stock vendor partition, `/vendor/bin/hw/android.hardware.audio.service` (and the legacy audio HAL loader) is a **32-bit ARM executable** — a 64-bit (`arm64`) HAL `.so` cannot be `dlopen`ed by a 32-bit process. NDK `TARGET_TRIPLE = "armv7a-linux-androideabi29"` produces a 32-bit ARM `.so` with SONAME `audio.primary.default.so` and `DT_NEEDED` limited to `liblog.so`, `libc.so`, `libm.so`, `libdl.so`.
- **tinyalsa statically linked**: tinyalsa (AOSP `external/tinyalsa` at `android-13.0.0_r18`, 14 `.c`/`.h` files + `NOTICE`) is compiled directly into the `.so` with `-fvisibility=hidden` — no dependency on system `libtinyalsa.so`, no `pcm_*`/`mixer_*` symbols exported dynamically. Only `HMI` and `HAL_MODULE_INFO_SYM` are exported.
- **How Android chooses which HAL `.so` to load**:
  - Legacy HAL loader (`hw_get_module_by_class("audio", ...)` called by `audio_hw_device` loading inside `android.hardware.audio.service`) searches `lib/hw/` under vendor for `audio.primary.<ro.hardware>.so` first, then falls back to **`audio.primary.default.so`**.
  - Because Redroid's vendor properties commonly set `ro.hardware=redroid` (or `ro.product.board`/`ro.hardware` fallback), installing **both** `audio.primary.default.so` and an identical `audio.primary.redroid.so` ensures whichever property is set, the module found is our ALSA HAL.
  - `primary_audio_policy_configuration.xml` (`halVersion="2.0"`, module `"primary"`) is included from parent `audio_policy_configuration.xml` via `<xi:include>` (leave the parent include untouched) and declares:
    - Output mix port `primary output` (`AUDIO_OUTPUT_FLAG_PRIMARY`, `AUDIO_FORMAT_PCM_16_BIT`, **`48000` Hz**, `AUDIO_CHANNEL_OUT_STEREO`).
    - Input mix port `primary input` (`AUDIO_FORMAT_PCM_16_BIT`, **`48000` Hz**, `AUDIO_CHANNEL_IN_MONO`).
    - Routes: `Speaker`, `Wired Headset`, `Wired Headphones` from `primary output`; `Built-In Mic` and `Headset Mic` to `primary input`.
- **What `audio_hw.c` actually does today (read from source)**:
  - **Streams**: opens `pcmC0D0p` for playback at 48 kHz / `S16_LE` / 2 channels (`period_size=1024`, `period_count=4`); opens `pcmC0D2c` for capture at 48 kHz / `S16_LE` / 2 channels on hardware and downmixes to mono when the client requests 1 channel (`in->out_channels == 1`).
  - **Mixer control lookup**: `k_ctl_specs` holds primary names, alternate spellings (handles both `Headphone Left Source` and `Headphone Left source`!), and verified `numid` fallback (tinyalsa uses 0-based index `numid - 1`), cached per `mixer` handle. Respects `set_parameters` (`routing`, `devices`, `connect`, `disconnect` keys) and `out_set_parameters` device masks.
  - **Pre-open DAPM sequencing**: before `pcm_open` on a stopped/standby path it calls `update_output_route_locked` -> `apply_output_route`, which enables AFE DL interconnects (`23`, `28`) and codec route (`Speaker` or `Headphone`), specifically avoiding `no backend DAIs enabled`.
  - **Extcon headphone jack auto-switching — ALREADY implemented in `audio_hw.c` today** (it is **not** only a future hook!):
    - `read_extcon_headphone()` reads `/sys/class/extcon/extcon0/state` for `HEADPHONE=1` and `MICROPHONE=1`.
    - `mt6357-accdet` extcon driver (from `drivers/extcon/mt6357-accdet.c`, extcon from PMIC ACCDET) provides `/sys/class/extcon/extcon0/state` on kernels where `pmic_accdet` / `EXTCON_MT6357` is enabled and loaded.
    - `update_output_route_locked()` is called from `out_write()` (throttled to at most once per **500 ms** via `EXTCON_POLL_INTERVAL_MS = 500`, and forced on stream start/routing changes) and switches between speaker and headphone **using mixer controls only — without closing PCM mid-playback** (`Speaker Switch=0` mute first when switching to HP, or HP off then `Lineout Volume=8` + `Line Out Source=Playback` + `Speaker Switch=1` for speaker). Output device reporting reflects `WIRED_HEADSET` (if `MICROPHONE=1` or policy requested headset), `WIRED_HEADPHONE`, or `SPEAKER`.
    - **What is not done yet in `audio_hw.c`**: capture routing stays on the built-in main mic (`apply_mic_route` always sets `ACC`/`AIN0`/`Main Mic Switch=1`) — it does not yet switch capture to a wired headset mic when `MICROPHONE=1`, and inline headset button key events from `mt6357-accdet` input device are not mapped to Android media key handling here. Also if `extcon0` is absent or `t216-audio-perms.rc` cannot make its `state` node world-readable (`0444`), `read_extcon_headphone()` simply returns false (speaker fallback) unless `out->devices` explicitly requests wired headset/headphone via policy routing.
  - **Permissions `.rc` (`t216-audio-perms.rc`)**: runs on `boot`, on `init.svc.vendor.audio-hal=running`, and on `sys.boot_completed=1` to `chown root audio` + `chmod 0660` the 5 ALSA nodes (`controlC0`, `pcmC0D0p`, `pcmC0D1p`, `pcmC0D2c`, `pcmC0D3c`) and `chmod 0444` `/sys/class/extcon/extcon0/state` so `audioserver` (`vendor.audio-hal` runs as `audioserver:audio`) can open them and read jack state.
  - **Installation (manual only, stub vendors only)**: `install_audio_hal.py` is a reversible **recovery-mode** installer (`--src-dir`, `--payload-dir`, `--adb`, `--serial`, `--dry-run`, `--local-root`, `--uninstall`) that is never invoked by default scripts. In addition to backing up originals to `.t216-orig` and verifying unmount via `grep -F ... /proc/mounts` (never `awk` in REC, never reboots/flashes/restarts services), it now has a **non-stub overwrite guard**: it aborts with `T216_NON_STUB_HAL_ABORT` (exit 9) if an existing `audio.primary.default.so` or other `audio.primary.*.so` is `>= 32768` bytes (larger than AOSP stubs) unless `--force-non-stub` is explicitly passed.
  - **Status**: cross-compiled and ELF32/SONAME/DT_NEEDED/dynamic-symbol checks passed offline. `Live Android AudioFlinger/AudioTrack/AudioRecord test: pending hardware run` — live AudioFlinger playback/record and jack switch validation still needs to be run on hardware.
