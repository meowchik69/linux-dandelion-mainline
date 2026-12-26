# nl80211 Wi-Fi Scanner (`nl80211_scan`)

Freestanding static AArch64 generic-netlink (`nl80211`) Wi-Fi scan trigger and BSS dumper. Uses direct Linux AArch64 syscalls (no libc, no dynamic linker), so it runs on Android bionic, Redroid shells, or minimal Linux systems without `iw` or `wpa_supplicant`.

## Files

- `nl80211_scan.c` — freestanding scanner source (includes `nl80211_scan_defs.h`). Scans `wlan0` by default; an optional first argument selects another interface name (e.g. `nl80211_scan p2p0`).
- `nl80211_scan_defs.h` — pre-generated `#define` values for the handful of `nl80211` command/attribute/BSS enums used by the scanner. Included so the tree is self-contained and can be compiled without kernel headers or Python present.
- `gen_nl80211_defs.py` — small stdlib-only Python 3 generator that parses the `nl80211_commands`, `nl80211_attrs`, and `nl80211_bss` enums from a kernel UAPI header `linux/nl80211.h` and emits `nl80211_scan_defs.h` (using a safe integer-only AST evaluator, never arbitrary `eval`).
- `build.sh` — regenerates `nl80211_scan_defs.h` into `BUILD_DIR` from your UAPI header when available (otherwise falls back to the shipped pre-generated header) and compiles a static AArch64 ELF. Build artifacts go to `BUILD_DIR` (default `./build`), not into the source directory unless requested.

## Build

Requirements: `clang` (with an AArch64 linker), and optionally `python3` plus `linux/nl80211.h` to regenerate constants from your exact kernel UAPI.

```sh
# Default: uses KERNEL_UAPI_INCLUDE=/usr/include (if linux/nl80211.h is there) to regenerate defs in ./build
./build.sh

# Point at a kernel source tree explicitly:
KERNEL_SRC=/path/to/linux ./build.sh

# Or point directly at the UAPI include directory (the one containing linux/nl80211.h):
KERNEL_UAPI_INCLUDE=/path/to/linux/include/uapi ./build.sh

# Choose custom intermediate and final output paths (useful for clean out-of-tree verification):
BUILD_DIR=/tmp/nl-build OUT=/tmp/nl80211_scan ./build.sh
```

Verify output: `file nl80211_scan` / `readelf -h nl80211_scan` should report `ELF 64-bit ... ARM aarch64`, statically linked, no `INTERP`.

To regenerate the shipped header by hand:

```sh
python3 gen_nl80211_defs.py "$KERNEL_UAPI_INCLUDE/linux/nl80211.h" nl80211_scan_defs.h
```

## Usage on device

1. Load the Wi-Fi kernel modules in order (`wmt_chrdev_wifi.ko` before `wlan_drv_gen4m.ko`, after common `mtk_btif_drv.ko` + `wmt_drv.ko` WMT bring-up — see `scripts/connectivity-loader.sh`).
2. Power Wi-Fi RF on via `/dev/wmtWifi` (`printf 1 > /dev/wmtWifi`) and wait until `wlan0` and `phy0` appear.
3. Bring the interface up so `NL80211_CMD_TRIGGER_SCAN` is accepted by cfg80211 (`nl80211_scan` triggers an active/passive broadcast scan on `wlan0`; the interface must be IFF_UP):
   ```sh
   ip link set wlan0 up
   # Or on minimal systems without ip(8), use ifconfig / busybox:
   # ifconfig wlan0 up
   ```
4. Run the scanner as root (or with `CAP_NET_ADMIN`):
   ```sh
   ./nl80211_scan
   # or for another interface:
   ./nl80211_scan wlan0
   ```
   Note: if `wpa_supplicant` / Android `wificond` is already running and holding a scan on the same phy, `TRIGGER_SCAN` can transiently return `EBUSY` (`-16`) or `EAGAIN` (`-11`); the tool retries up to 4 attempts and still attempts the `GET_SCAN` dump.

## Expected output tokens and exit codes

```text
NL80211_SCAN START
wlan0_ifindex=17
nl80211_family_id=21 rc=0
SCAN_TRIGGER_ACK_OK
BSS idx=0 ssid="ExampleSSID" bssid=aa:bb:cc:dd:ee:ff freq_mhz=2412 chan=1 signal_dbm=-52 rsn=1 wpa=0
BSS idx=1 ssid="" bssid=11:22:33:44:55:66 freq_mhz=5180 chan=36 signal_dbm=-78 rsn=1 wpa=1
SCAN_BSS_COUNT=2
WIFI_SCAN_PASS
```

- Per-network lines start with `BSS ` and contain `idx=`, `ssid="..."` (non-printable SSID bytes rendered as `.`, `<none>` for hidden SSID not seen in IEs), `bssid=`, `freq_mhz=`, `chan=`, `signal_dbm=` (integer dBm derived from `NL80211_BSS_SIGNAL_MBM` hundredths of dBm), `rsn=` and `wpa=`.
- `SCAN_BSS_COUNT=<N>` reports how many BSS entries were parsed from the `NL80211_CMD_GET_SCAN` dump.
- `WIFI_SCAN_PASS` is printed and exit code is `0` when `SCAN_BSS_COUNT > 0`.
- `WIFI_SCAN_EMPTY` is printed and exit code is `7` when the dump completed without `NLMSG_ERROR` but 0 BSS entries were returned (for example, RF off / no APs in range / interface not up / `SCAN_TRIGGER_NOT_ACKED`).

| Failure token | Exit code | Meaning |
|---|---|---|
| `IFACE_MISSING (power on Wi-Fi first via /dev/wmtWifi)` | `3` | Interface (default `wlan0`) not in `/sys/class/net/` — Wi-Fi RF is off or `wlan_drv_gen4m` not loaded. |
| `NETLINK_SOCKET_FAIL` | `4` | `socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC)` failed. |
| `NETLINK_BIND_FAIL` | `5` | Netlink `bind` failed. |
| (family resolve failed) `nl80211_family_id=0 rc=<neg>` | `6` | `nl80211` generic netlink family could not be resolved (cfg80211/nl80211 not registered). |
| `WIFI_SCAN_EMPTY` | `7` | Dump finished but zero BSS entries found. |
| `0` with `WIFI_SCAN_PASS` | `0` | Success (`count > 0`). |
