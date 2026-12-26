# BTMGMT Public Address Setter (`bt_mgmt_set_addr`)

Minimal freestanding AArch64 utility that provisions a valid Bluetooth public address via the **standard Linux Bluetooth Management (`BTMGMT`) interface** (`HCI_CHANNEL_CONTROL`) — the upstream-recommended way to bring up `btmtk_wmt` on Redmi 9A (`dandelion`, MT6765).

No libc, no `libbluetooth`, and no dynamic linker — it uses direct Linux AArch64 `svc #0` syscalls so it runs on BlueZ Linux systems, Android, Redroid, and minimal initramfs shells alike.

## Why BTMGMT instead of HCI User Channel for normal bring-up?

- `haretic`'s `btmtk_wmt` (`drivers/staging/mtk-connectivity/bt/btmtk_wmt.c`, commit `f2242087b7`) intentionally checks `HCI_OP_READ_BD_ADDR` during `btmtk_wmt_setup` and, when the controller reports MediaTek's ROM default placeholder `BDADDR_MTK_CONSYS` (printed as `00:00:46:76:63:01`), sets **`HCI_QUIRK_INVALID_BDADDR`** and leaves the device in **`unconfigured`** (`HCI_UNCONFIGURED`) state, printing `no device address programmed`.
- Its code comment states this explicitly:
  > *"The stock HAL programs the address from NVRAM on every power on. Without it, leave the controller unconfigured so that userspace (**btmgmt public-addr**, the mainline `set_bdaddr` service) sets one."*
- In BlueZ / Linux mgmt, an `unconfigured` controller refuses normal `HCIDEVUP` (`-EOPNOTSUPP`) and normal `hciconfig` usage until configured. Setting a valid public address via `BTMGMT_CMD_SET_PUBLIC_ADDR` writes `hdev->public_addr`, clears `HCI_UNCONFIGURED`, clears `mgmt_index_removed` for the unconfigured index and emits normal `MGMT_EV_INDEX_ADDED`, and **queues kernel `power_on` automatically** — so afterwards standard BlueZ (`hciconfig hci0 up` or `HCIDEVUP` on a raw HCI socket, `bluetoothctl`, BlueZ `bluetoothd`) works normally without touching an HCI user channel.
- `bt_hci_user_test` (in `tools/bt-hci-test/`) is retained **only** as a low-level diagnostic/experimental HCI user-channel + vendor `0xFC1A` test — it is not the normal bring-up flow.

## Build

Requires `clang` with lld (`-fuse-ld=lld`; `build.sh` falls back to clang's default linker if lld is unavailable).

```sh
./build.sh
# Optional custom output path:
OUT=/tmp/bt_mgmt_set_addr ./build.sh
```

Produces static `ELF64` `EM_AARCH64` executable `bt_mgmt_set_addr` (`Machine: AArch64`, no `INTERP`, no `NEEDED`).

## Usage

```sh
# Set explicit public BDADDR on hci0 (default index 0 when omitted):
./bt_mgmt_set_addr 22:67:65:00:00:42
./bt_mgmt_set_addr 22:67:65:00:00:42 0

# Also issue HCIDEVUP (0x400448c9) on a raw HCI_CHANNEL_RAW socket after PASS
# (best-effort; set_public_address already queues kernel power_on automatically):
./bt_mgmt_set_addr 22:67:65:00:00:42 0 --up

# Omit MAC to auto-derive a deterministic locally administered unicast address
# from an FNV-1a hash of eMMC CID (never prints raw CID; local bit set, unicast bit clear):
./bt_mgmt_set_addr
./bt_mgmt_set_addr --auto 0 --up   # explicit --auto + index 0 + HCIDEVUP
```

Run as **root** (or with `CAP_NET_ADMIN`; management commands require a trusted socket — `hci_sock.c` marks sockets trusted when `capable(CAP_NET_ADMIN)` on `bind`).

Arguments (in any order with optional flags):
- MAC `XX:XX:XX:XX:XX:XX` (optional): unicast BDADDR (rejects multicast bit `0x01` in the first displayed octet, all-zero, all-`0xff`). Internally converted to little-endian byte order on the wire (for `"22:67:65:00:00:42"`, payload bytes are `{0x42, 0x00, 0x00, 0x65, 0x67, 0x22}` — note in a 6-byte little-endian buffer `out_le[5]` is the first displayed octet `0x22`). `--auto` forces auto-derived MAC even if a numeric argument is present.
- `hci_index` (`0`–`255`, default `0` for `hci0`).
- `--up` (optional flag): after `BTMGMT_SET_BDADDR_PASS`, sends `HCIDEVUP` (`0x400448c9`, `arg = dev` integer) on a fresh unbound `AF_BLUETOOTH` `SOCK_RAW` socket (`HCI_CHANNEL_RAW`), logging `HCIDEVUP attempt=N ret=...` (non-fatal for already-up `EALREADY`).

### Non-persistence & subsequent opens

Both `btmtk_wmt` (`HCI_QUIRK_NON_PERSISTENT_SETUP` set in `btmtk_wmt_init`) and the controller RAM state lose the programmed address when BT powers off via WMT. The kernel handles this automatically once `hdev->public_addr` is set: `hci_dev_init_sync` (`net/bluetooth/hci_sync.c`) checks `bacmp(&hdev->public_addr, BDADDR_ANY) && hdev->set_bdaddr` and re-calls `btmtk_wmt_set_bdaddr` (vendor `0xFC1A`) on every open. However, a **full module reload / device cold boot** resets `hdev->public_addr` to `BDADDR_ANY`, so `connectivity-loader.sh load-bt` re-runs `bt_mgmt_set_addr` whenever it loads/configures `btmtk_wmt`.

### What it does internally

1. Opens `socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI)` and binds `struct sockaddr_hci { .hci_family = AF_BLUETOOTH, .hci_dev = HCI_DEV_NONE (0xffff), .hci_channel = HCI_CHANNEL_CONTROL (3) }`.
2. Sends `BTMGMT_CMD_READ_CONFIG_INFO` (`0x0037`, payload `len = 0`) with controller `id = hci_index` (`mgmt_hdr { u16 cmd, u16 id, u16 len }`).
3. Waits for `BTMGMT_EV_CMD_COMPLETE` (`0x0001`) whose inner `ev.cmd == 0x0037`:
   - Parses `manufacturer` (`u16`), `supported_options` (`u32`), and `missing_options` (`u32`) after the 9-byte `ev` header (`struct mgmt_ev_hdr` is `btmgmt_hdr` + `u16 cmd` + `u8 status`; see `include/net/bluetooth/mgmt.h`).
   - Checks `missing_options & BTMGMT_OPT_PUBLIC_ADDRESS` (`1 << 1` = `0x2`).
4. If `BTMGMT_OPT_PUBLIC_ADDRESS` is missing:
   - Sends `BTMGMT_CMD_SET_PUBLIC_ADDR` (`0x0039`, payload `len = 6` bytes little-endian BDADDR).
   - Waits for `BTMGMT_EV_CMD_COMPLETE` (`0x0001`) with inner `cmd == 0x0039` and `status == 0` (the kernel's `send_options_rsp` appends a 4-byte `missing_options` LE payload after the `status` byte — `mgmt_xfer` keys on the 9-byte header + `status`, so extra data bytes are handled naturally).
   - Optionally re-queries `READ_CONFIG_INFO` and confirms `missing_options` no longer has `BTMGMT_OPT_PUBLIC_ADDRESS`. Note: `set_public_address` (`net/bluetooth/mgmt.c:8679-8688`) clears `HCI_UNCONFIGURED` and queues `power_on` right after sending `CMD_COMPLETE` — once `power_on` sets `HCI_CONFIG`, mgmt queries on that index return `INVALID_INDEX` (`0x11`) by design (`hci_sock.c:1694-1699`) until setup finishes. The tool therefore treats `0x11`/`0x0a` on that post-check as **informational** (`controller power-on in progress`), never a failure.
5. Handles asynchronous `BTMGMT_EV_UNCONF_INDEX_ADDED` (`0x001d`) by re-querying config info, ignores unrelated command completions (such as internal `auto power_on` commands after `SET_PUBLIC_ADDR`), and retries transient `BUSY` (`0x0a`), `INVALID_INDEX` (`0x11`, which `hci_sock.c` returns while `HCI_INIT`/`HCI_SETUP`/`HCI_CONFIG` is in progress), or per-command poll timeout every 500 ms (up to 40 attempts ≈ 20 s+ budget).
   - **Important kernel rule**: `set_public_address` in `net/bluetooth/mgmt.c` rejects `SET_PUBLIC_ADDR` with `MGMT_STATUS_REJECTED` (`0x0b`) if the controller is **already powered on** (`hdev_is_powered(hdev)`). Do **not** run `HCIDEVUP` / `hciconfig up` before `bt_mgmt_set_addr` on an unconfigured controller — send `SET_PUBLIC_ADDR` first; the kernel powers it on automatically as part of configuring it.

### Expected output and exit codes

Example on fresh `btmtk_wmt` with ROM default placeholder BDADDR:

```text
BTMGMT_SET_ADDR START id=0 addr=22:67:65:00:00:42 explicit_mac=1
BTMGMT_CONTROL_BIND_OK
BTMGMT_EV=0x1 cmd=0x37 status=0x0
BTMGMT_CONFIG_INFO manufacturer=0x46 supported_options=0x2 missing_options=0x2
BTMGMT_EV=0x1 cmd=0x39 status=0x0
BTMGMT_EV=0x1 cmd=0x37 status=0x0
BTMGMT_CONFIG_INFO_AFTER missing_options=0x0
BTMGMT_SET_BDADDR_PASS
```

| Token | Meaning | Exit code |
|---|---|---|
| `BTMGMT_CONTROL_BIND_OK` | Bound to `HCI_CHANNEL_CONTROL` (`hci_dev = 0xffff`). | — |
| `BTMGMT_CONFIG_INFO manufacturer=0x.. supported_options=0x.. missing_options=0x..` | Response of `READ_CONFIG_INFO` (`0x0037`) with `status=0`. `0x2` = `BTMGMT_OPT_PUBLIC_ADDRESS`. | — |
| `BTMGMT_EV=0x1 cmd=0x39 status=0x0` | `SET_PUBLIC_ADDR` Command Complete with `status == 0`. | — |
| `BTMGMT_CONFIG_INFO_AFTER missing_options=...` | Post-set config query confirming public-address option is now satisfied. | — |
| `BTMGMT_SET_BDADDR_PASS` | Public address is configured (or already satisfied). | `0` |
| `HCIDEVUP attempt=0 ret=0` | (With `--up` flag) `HCIDEVUP` issued on raw socket; non-fatal if already powering on. | — |
| `BTMGMT_SET_BDADDR_FAIL reason=INVALID_MAC_ARG` / `INVALID_HCI_INDEX` | Bad CLI argument. | `2` |
| `reason=SOCKET_FAIL` / `CONTROL_BIND_FAIL` | Socket create or `bind(HCI_CHANNEL_CONTROL)` failed (check root/CAP_NET_ADMIN and `btmtk_wmt` loaded). | `3` / `4` |
| `reason=READ_CONFIG_INFO_FAILED` | `READ_CONFIG_INFO` returned non-retriable mgmt error status. | `5` |
| `reason=SET_PUBLIC_ADDR_FAILED` (e.g. `status=0xB` = `REJECTED` because controller already powered) | `SET_PUBLIC_ADDR` failed; make sure `hciconfig up` / `HCIDEVUP` wasn't run on an unconfigured/powered state before `bt_mgmt_set_addr`. | `6` |
| `reason=PUBLIC_ADDR_STILL_MISSING_AFTER_SET` / `RETRY_EXHAUSTED` | Config info still reports public address missing or retries exhausted. | `7` / `8` |

## After it passes: standard BlueZ operation

Once `BTMGMT_SET_BDADDR_PASS` prints, the kernel has already queued controller power-on and registered a normal configured BlueZ index:

```sh
# If hciconfig (bluez tools) exists:
hciconfig hci0
hciconfig hci0 up   # should now succeed (or already be UP RUNNING)

# Or bring up via HCIDEVUP on a raw HCI socket (unbound socket = HCI_CHANNEL_RAW),
# ioctl number 0x400448c9, argument = integer dev index:
# python3/perl or a tiny C call: ioctl(socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI), 0x400448c9, 0)
```

(Note: `HCIDEVUP` ioctl takes `dev` directly as the ioctl's third argument value `arg` — see `hci_sock_ioctl` `case HCIDEVUP: return hci_dev_open(arg);` in `net/bluetooth/hci_sock.c`, not a pointer to an `int`.)

Standard BlueZ `bluetoothd` / `btmgmt` commands now work against `hci0` because it is a regular configured controller rather than `unconfigured`.
