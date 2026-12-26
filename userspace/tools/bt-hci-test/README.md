# Bluetooth HCI User-Channel & BDADDR Diagnostic Test (`bt_hci_user_test`)

> **DIAGNOSTIC / EXPERIMENTAL TOOL — NOT the normal Bluetooth bring-up path.**
> Normal bring-up on `btmtk_wmt` uses the standard Linux **BTMGMT** interface via [`../bt-mgmt-set-addr/`](../bt-mgmt-set-addr/README.md) (`bt_mgmt_set_addr <BDADDR> [hci_index]`), which sets `hdev->public_addr` through BlueZ's management interface, clears `HCI_UNCONFIGURED`, and lets the kernel power the controller on normally. This tool binds the exclusive **HCI user channel** (which detaches the controller from BlueZ management while bound) and writes the RAM BDADDR via vendor command `0xFC1A` directly. Use it only to verify low-level HCI/WMT functionality.

Freestanding static AArch64 userspace tool that exercises the MediaTek `btmtk_wmt` Bluetooth controller through the Linux BlueZ kernel HCI socket interface. It uses direct Linux AArch64 `svc #0` syscalls and links **no libc and no dynamic linker**, so the resulting binary runs on Android bionic, a minimal initramfs, or any AArch64 Linux rootfs.

## Build

Requirements: `clang` (with an AArch64 linker, either `ld.lld` via `-fuse-ld=lld` or `aarch64-linux-gnu-ld`) and `bash`.

```sh
./build.sh
# Custom output path or compiler:
OUT=/tmp/bt_hci_user_test CC=clang-18 ./build.sh
```

`build.sh` produces a static `ELF64` `EM_AARCH64` executable named `bt_hci_user_test` next to the script (override with `OUT=...`). Verify with `file bt_hci_user_test` or `readelf -h bt_hci_user_test` (`Machine: AArch64`, no `INTERP` segment, no `NEEDED` entries).

## Prerequisites on device

1. Common WMT stack loaded (`mtk_btif_drv.ko`, then `wmt_drv.ko` left resident, firmware path configured; see `scripts/connectivity-loader.sh`).
2. `btmtk_wmt.ko` loaded (`insmod btmtk_wmt.ko`). It registers `hci0` (or `hci<index>`) and downloads the MCU patch and calibration on open (`BT function on (chip 0x6765 ...)` in dmesg).
3. Run as root (or a user with `CAP_NET_ADMIN` for HCI raw/user-channel sockets).

Note: `btmtk_wmt` is the BlueZ HCI driver built from the connectivity `bt` directory — it is **not** the proprietary Android STP driver (`bt_drv.ko` creating `/dev/stpbt` for `libbluetooth_mtk.so`).

## Usage

```sh
./bt_hci_user_test [hci_index]
```

- `hci_index` defaults to `0` (`hci0`).
- Default BDADDR written during the test is the locally administered unicast address `22:67:65:00:00:42` (see `mac_param` in `bt_hci_user_test.c`; edit `mac_param` to choose a different address).

### What it does, step by step

1. Opens two HCI sockets: `ctl` (left unbound, so it stays on the default `HCI_CHANNEL_RAW` channel) and `ufd` (bound to `HCI_CHANNEL_USER`, `channel = 1`, for `dev = hci_index`).
2. Retries `bind()` on `ufd` up to 40 times at 500 ms intervals (20 s budget) until `btmtk_wmt` setup settles.
3. Issues `HCIDEVUP` on `ctl` (the `HCI_CHANNEL_RAW` socket) and sleeps 500 ms.
4. Sends `Read_BD_ADDR` (`0x1009`) over the user channel and prints `INITIAL_BDADDR`.
5. Sends MTK vendor command `0xFC1A` (`btmtk_wmt_set_bdaddr`) to write a runtime RAM BDADDR (`22:67:65:00:00:42`, little-endian HCI parameter bytes), then issues `Read_BD_ADDR` (`0x1009`) again and checks readback.
6. Sends `Read_Local_Version_Information` (`0x1001`).
7. Issues `HCIDEVDOWN` on `ctl` so `btmtk_wmt_close` powers BT off cleanly, then closes both sockets (closing the last user-channel fd also drops the user channel).

## Expected output tokens and exit codes

Key stdout lines on success (hex dump lines elided):

```text
BT_HCI_USER_TEST START dev=0
sockets ctl=3 ufd=4
HCI_USER_BIND_OK attempt=0
HCIDEVUP ioctl ret=0
HCI_CMD opcode=0x1009 write_ret=4
HCI_RX len=13 hex=04 0e 0a 01 09 10 00 01 63 76 46 00 00
CMD_COMPLETE_MATCH status=0x00
INITIAL_BDADDR=00:00:46:76:63:01
HCI_CMD opcode=0xfc1a write_ret=10
...
CMD_COMPLETE_MATCH status=0x00
HCI_CMD opcode=0x1009 write_ret=4
...
CMD_COMPLETE_MATCH status=0x00
NEW_BDADDR=22:67:65:00:00:42
MAC_WRITE_READBACK_MATCH=YES
HCI_CMD opcode=0x1001 write_ret=4
...
CMD_COMPLETE_MATCH status=0x00
HCIDEVDOWN ioctl ret=0
BT_HCI_FULL_PASS
```

| Token | Meaning |
|---|---|
| `BT_HCI_USER_TEST START dev=<n>` | Start of run for `hci<n>`. |
| `HCI_USER_BIND_OK attempt=<i>` | `bind(HCI_CHANNEL_USER)` succeeded on attempt `i` (implies controller `open` + `setup` completed). |
| `HCIDEVUP ioctl ret=<n>` | Result of `HCIDEVUP` on the raw control socket (`0` on success). |
| `CMD_COMPLETE_MATCH status=0xXX` | Matching HCI Command Complete event for the requested opcode with status byte `0xXX` (`0x00` = success). |
| `INITIAL_BDADDR=XX:XX:XX:XX:XX:XX` | Controller BDADDR read before writing the vendor address. |
| `NEW_BDADDR=XX:XX:XX:XX:XX:XX` | Controller BDADDR read back after `0xFC1A`. |
| `MAC_WRITE_READBACK_MATCH=YES` | Readback BDADDR equals `22:67:65:00:00:42`. |
| `BT_HCI_FULL_PASS` | All required steps succeeded (exit code `0`). |
| `BT_HCI_PARTIAL_FAIL` | BDADDR set/readback or match failed (exit code `20`). |
| `SOCKET_FAIL` | `socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI)` failed (exit code `1`). |
| `HCI_USER_BIND_ALL_RETRIES_FAILED` | User-channel `bind()` never succeeded within 20 s (exit code `11`). |
| `HCIDEVUP_FAILED` | `HCIDEVUP` ioctl failed (exit code `12`). |

## Verified hardware facts (6 GB MT6765 Redmi 9A `dandelion` running 7.3.8)

- **Module bring-up**: `btmtk_wmt.ko` binds `hci0`, downloads the MCU patch and completes calibration (`BT function on (chip 0x6765 ...)` in dmesg).
- **Default address quirk**: out of reset, the controller reports the MTK placeholder address (`BDADDR_MTK_CONSYS`; read back as `00:00:46:76:63:01` — on-air little-endian bytes `01 63 76 46 00 00`, i.e. the reversed byte order of the placeholder string). `btmtk_wmt_setup` detects this and sets `HCI_QUIRK_INVALID_BDADDR`, so BlueZ marks `hci0` **unconfigured**. While `unconfigured`, normal `HCIDEVUP` requests that do not go through a user channel are rejected by `hci_dev_open` (`net/bluetooth/hci_core.c`) with `-EOPNOTSUPP`. **Normal fix**: run `bt_mgmt_set_addr` (`tools/bt-mgmt-set-addr/`) which uses standard `BTMGMT_CMD_SET_PUBLIC_ADDR` (`0x0039`), clearing `HCI_UNCONFIGURED` and queueing kernel `power_on` (and stores `hdev->public_addr` so `set_bdaddr` re-programs the address on every subsequent open despite `HCI_QUIRK_NON_PERSISTENT_SETUP`). The RAM-only BDADDR write via vendor `0xFC1A` below (or `SET_PUBLIC_ADDR`) is **not persisted to NVRAM/eFuse** across controller power cycles; re-run `bt_mgmt_set_addr` after a fresh `load-bt` / cold boot.
- **Why `bt_hci_user_test` works while unconfigured**: binding `HCI_CHANNEL_USER` sets `HCI_USER_CHANNEL` before `hci_dev_open(hdev->id)` (`net/bluetooth/hci_sock.c`), so `hci_dev_open`'s `HCI_UNCONFIGURED -> -EOPNOTSUPP` check passes and `HCIDEVUP` on the separate raw socket (`flush_workqueue(hdev->req_workqueue)`) succeeds because `hci_dev_init_sync` skips full `hci_init_sync` while `HCI_USER_CHANNEL` is set. Once the last user-channel fd closes, normal BlueZ management still requires `bt_mgmt_set_addr` to make `hci0` a configured adapter.
- **User-channel `bind()` `-EBUSY`**: `bind()` on an `HCI_CHANNEL_USER` socket returns `-EBUSY` (`-16`) while controller flags `HCI_INIT`, `HCI_SETUP`, or `HCI_UP` are still set. Always retry/wait for setup to settle (as this tool does) instead of failing on the first `-EBUSY`.
- **`HCIDEVUP` socket channel rule**: issue `HCIDEVUP` ioctl on a separate `HCI_CHANNEL_RAW` socket (an unbound HCI socket defaults to `HCI_CHANNEL_RAW`). Calling `HCIDEVUP` ioctl on a socket already bound to `HCI_CHANNEL_USER` returns `-EBADFD`.
- **BlueZ vs Android Bluetooth HAL**: this verifies the BlueZ HCI path end to end. Stock Android's Bluetooth app/HAL on this board expects MediaTek's proprietary STP stack (`/dev/stpbt` from `bt_drv.ko` + `libbluetooth_mtk.so`), which is not present in this mainline driver set. Android UI Bluetooth therefore needs a BlueZ-based stack (or an HCI user-channel-compatible BT stack) rather than the stock MTK STP HAL.
