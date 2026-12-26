# FunctionFS ADB Supervisor (`ffs-adb-supervisor.sh`)

Resilient userspace supervisor for a **configfs USB composite gadget** combining **dual ACM serial (`acm.usb0` + `acm.usb1`)** with **FunctionFS ADB (`ffs.adb`)**, using `adbd` managed by Android properties (`init.svc.adbd`, `ctl.stop`/`ctl.start`, `sys.usb.ffs.ready`, `sys.usb.config`).

Files:
- `ffs-adb-supervisor.sh` — supervisor daemon (`daily` mode).
- `test_ffs_adb_supervisor.bash` — self-contained offline mock/fault-injection suite (runs as unprivileged user; never touches USB, configfs, `adbd`, or real kernel modules).

## Why not just `g_ether` / `adb` or RNDIS?

On MediaTek MT6765 (`musb-hdrc.0` gadget), FunctionFS `ffs.adb` gives native, fast USB ADB directly (measured **~45 MB/s `adb push`**) without an IP network, without needing Microsoft RNDIS drivers on Windows, and without RNDIS enumeration issues. RNDIS on Windows in testing hit **Code 10** (`0xc0000001`; suspected hardcoded `bDataInterface` and/or missing MS OS 1.0 compatible-ID descriptors in `f_rndis.c`, not proven as the sole cause) — FunctionFS ADB avoids RNDIS entirely while keeping dual ACM (`ttyGS0`/`ttyGS1`) functions linked for diagnostics.

## Prerequisites (configfs layout)

The script **expects the gadget and dual-ACM functions/config symlinks to already exist** in configfs (typically created once by vendor init `.rc` at USB bring-up):

- Gadget directory: `G = $FFS_CONFIGFS_ROOT/$FFS_GADGET_NAME` (defaults to `/sys/kernel/config/usb_gadget/g1`).
  - On **Android**, configfs is normally mounted at `/config`, so pass `FFS_CONFIGFS_ROOT=/config/usb_gadget` (and a gadget name your init does not manage itself, or set `FFS_OWN_INIT_GADGET=1` if you are explicitly replacing Android's USB gadget management).
  - On **generic Linux**, configfs is usually mounted at `/sys/kernel/config` (default).
- Required inside `G` before starting:
  - `idVendor` = `0x1d6b` (Linux Foundation), `idProduct` = `0x0104` (configurable via `FFS_IDVENDOR`/`FFS_IDPRODUCT` — must match what you set up), writable `UDC`.
  - `functions/acm.usb0` with `port_num` = `0` and `functions/acm.usb1` with `port_num` = `1`.
  - Config dir `configs/$FFS_CONFIG_NAME` (default `c.1`) containing symlinks `acm.usb0 -> ../../functions/acm.usb0` and `acm.usb1 -> ../../functions/acm.usb1`, and **no unexpected extra symlinks** (the script validates exact `layout()` before binding).
- The script itself creates `functions/ffs.adb` if absent, mounts FunctionFS at `FFS_MOUNT_DIR` (`/dev/usb-ffs/adb` by default), symlinks `configs/$FFS_CONFIG_NAME/ffs.adb` when ready, and removes the instance on clean shutdown.

Start (as root):

```sh
# Example for dandelion custom-Android (adbd via Android init, non-init-owned gadget name or owned explicitly):
FFS_CONFIGFS_ROOT=/config/usb_gadget FFS_GADGET_NAME=g1 FFS_CONFIG_NAME=c.1 \
FFS_UDC_NAME=musb-hdrc.0 FFS_OWN_INIT_GADGET=1 \
sh /vendor/bin/ffs-adb-supervisor.sh daily
```

## Configuration environment variables

| Variable | Default | Meaning |
|---|---|---|
| `FFS_CONFIGFS_ROOT` | `/sys/kernel/config/usb_gadget` | configfs `usb_gadget` root (use `/config/usb_gadget` on Android) |
| `FFS_GADGET_NAME` | `g1` | gadget directory name (`G = $FFS_CONFIGFS_ROOT/$FFS_GADGET_NAME`) |
| `FFS_CONFIG_NAME` | `c.1` | configuration directory name (`C = $G/configs/$CONFIG_NAME`) |
| `FFS_MOUNT_DIR` | `/dev/usb-ffs/adb` | FunctionFS mountpoint (`D`) |
| `FFS_MOUNT_OPTS` | `uid=2000,gid=2000,rmode=0770,fmode=0660,noatime,nosuid,nodev,noexec` | FunctionFS `-o` options (note: `no_disconnect` defaults to `0` — see below) |
| `FFS_UDC_CLASS_DIR` | `/sys/class/udc` | UDC class directory |
| `FFS_UDC_NAME` | `musb-hdrc.0` | UDC name to bind; set `FFS_UDC_NAME=""` to auto-select the single UDC found in `FFS_UDC_CLASS_DIR` |
| `FFS_IDVENDOR` / `FFS_IDPRODUCT` | `0x1d6b` / `0x0104` | Expected gadget `idVendor`/`idProduct` strings |
| `EXPECTED_KERNEL_RELEASE` | `""` (empty) | If non-empty: require exact `uname -r` match. If empty: accept any `7.3*` release and log the matched release to kmsg (`FFS_ADB_SUP kernel_release_ok ...`). Set an exact value (e.g. `7.3.8-userxd+`) to pin strictly, or any other release string on non-7.3 kernels. |
| `REQUIRE_PREEMPT` | `1` | `1` requires `uname -v` matching `#* SMP PREEMPT*`; set `0` to disable the PREEMPT check. |
| `FFS_OWN_INIT_GADGET` | `0` | If `0`, refuses to attach when `getprop sys.usb.configfs` = `1` (so it never fights Android's own `UsbDeviceManager` gadget manager). Set `1` when this script is deliberately the owner of the gadget. |

Preflight exits with `rc = 77` (and changes nothing on USB) if root, kernel release/preempt policy, gadget dir, `configfs` filesystem magic (`0x62656570`), single matching UDC, `idVendor`/`idProduct`, or `layout()` checks fail. Calling with anything other than the single argument `daily` exits `64`.

## Safety invariants (and why they exist)

1. **Never bind UDC with unready `ffs.adb` linked**:
   In Linux `f_fs.c`, `ffs_do_functionfs_bind` autoconfigures endpoints via `usb_ep_autoconfig_ss()`, which sets `ep->claimed = true` on the gadget's endpoint pool *immediately* (`drivers/usb/gadget/epautoconf.c`). If descriptors aren't ready yet, `bind` fails with `-ENODEV` — but endpoints already claimed by `usb_ep_autoconfig*` on that failed attempt can leak `ep->claimed` for that pool, breaking subsequent endpoint assignment. The script therefore checks **all** of: `F/ready == 1`, `D/ep0`, `D/ep1`, `D/ep2` exist, `init.svc.adbd == running`, and `sys.usb.ffs.ready == 1` *before* `udc "$CTRL"`.
2. **Never unlink symlinks or `rmdir` while UDC is bound**:
   `safe_unlink_ffs` always runs `ensure_unbound` first; `teardown_ffs` unbinds before `umount` and before `rmdir "$F"`; `ln -sn` and `rm "$L"` in `attach_ffs` happen only after `ensure_unbound`.
3. **Unbind UDC with an empty newline, never `"none"`**:
   `udc ''` executes `echo "" > "$G/UDC"`, writing a single `\n` byte. Linux configfs `udc_store` trims trailing newlines, so the kernel sees an empty string and unbinds cleanly (the script then reads back `UDC` and verifies it equals `""`). Writing the literal string `"none"` is **wrong** on mainline configfs — it is treated as a UDC controller *name* lookup and fails with `-ENODEV`. Always unbind with `echo "" > UDC` (empty string), never `echo none`.
4. **Fallback dual ACM during backoff; never exit permanently on transient failures**:
   On any FFS attach failure, `bind_acm_fallback` unlinks `ffs.adb` (while unbound) and binds the dual-ACM configuration to the UDC *before* sleeping in backoff (5 s stepping up to a 30 s cap). The daemon keeps retrying until signaled. Repeated failures (`_fail_streak >= 3` while FFS is mounted) also trigger a clean unbound `adbd` restart (`ensure_unbound && restart_adbd`) with a fresh backoff slate.
5. **15 s grace window for `init`-managed `adbd`**:
   When descriptors aren't ready, `prepare_ffs` first waits up to **15 seconds** for `init`'s own `adbd` auto-restart/restart-on-close to finish and re-publish FFS descriptors (`ready` becomes true). Only after that grace window expires does it call `setprop ctl.stop adbd` / `setprop ctl.start adbd`, and then waits up to 30 s for readiness. The mock test `adbd-crash-autorecover` explicitly asserts **zero `ctl.stop` calls** inside the 15 s window after an injected `adbd` crash.
6. **Known MUSB `ttyGS0` hangup side-effect (`hung_up_tty_fops`)**:
   On MediaTek **MUSB** (`musb-hdrc`), unbinding/rebinding a composite gadget that contains ACM `ttyGS0` triggers USB disconnect -> `tty_hangup()` in the serial core. `tty_hangup` swaps the tty file operations of **every already-open `ttyGS0` file descriptor** to `hung_up_tty_fops` permanently (the old file description never rebinds to the new `ttyGS0` session).
   - **Practical consequence**: if `init` (PID 1) opened a serial console shell on `/dev/ttyGS0` *before* USB bring-up, then the first gadget bind/unbind/rebind **kills that console permanently on the old fd** — reads return EOF (`0`) and even a brand-new open of `/dev/ttyGS0` behaves differently; PID 1's `respawn` console on `ttyGS0` will spin or hang forever and will never receive new serial input after rebind.
   - **Bring-up guidance**: do **not** put a primary `init` console on `ttyGS0` (`console=/dev/ttyGS0` or `service console /system/bin/sh ... ttyGS0`) when using composite USB gadget rebinds on MUSB. Use real UART (`ttyS0`) for serial console, and FunctionFS ADB for shell/file transport.

## `adbd` restarts and FunctionFS `no_disconnect` / `ffs_closed`

FunctionFS mount option `no_disconnect` (default `0`) changes what happens when `adbd` closes `ep0`:

- With `no_disconnect=0` (the default used by this supervisor):
  - When `adbd` closes all FunctionFS fds (`ffs_data_closed`), FFS enters `FFS_CLOSING` and calls `ffs_data_reset()` — descriptor readiness is dropped (`ffs->state = FFS_CLOSING`, `desc_ready` cleared), and if the function had been bound to a gadget (`FFS_FL_BOUND` set), `ffs_closed()` calls `unregister_gadget_item(ci)` (`drivers/usb/gadget/function/f_fs.c`: `if (test_bit(FFS_FL_BOUND, &ffs->flags)) unregister_gadget_item(ci)`).
  - For a gadget composed with legacy `g_ffs`, `functionfs_closed_callback` triggers gadget auto-unregister on `adbd` restart. In a **configfs** composite gadget, closing/restarting `adbd` still resets FFS descriptor state and drops UDC binding / triggers disconnect, so **all endpoints must renegotiate and `adbd` must rewrite descriptors and strings on `/dev/usb-ffs/adb/ep0` and reopen `ep1`/`ep2` before FFS is ready again**.
  - This is why the supervisor must treat `adbd` restart as "wait for full FFS readiness again" (with the 15 s grace window first), and must not rebind `ffs.adb` until `ready` is true again.
- With `no_disconnect=1` (the option Android's `init.usb.rc` sometimes uses, e.g. `mount functionfs adb /dev/usb-ffs/adb ... no_disconnect=1`):
  - Closing `adbd` instead puts the function in `FFS_DEACTIVATED` (`u_fs.h` comment: *"The function will remain in deactivated state until filesystem is umounted or ep0 is opened again"*): `ep1`/`ep2` files are deleted and setup requests are stalled while UDC remains bound, until `adbd` reopens `ep0` and rewrites descriptors. Because `ffs.adb` stays linked while in `FFS_DEACTIVATED`, a supervisor relying on `ready` (`ep1`/`ep2` presence) must still avoid concurrent configfs topology changes while UDC is bound.

## Offline verification

Run the mock suite (works as unprivileged `nobody`; only writes temporary fixtures under `/tmp/ffs-adb-test.*`):

```bash
bash scripts/test_ffs_adb_supervisor.bash
```

Covers 9 fault scenarios (normal attach & clean teardown leaving dual-ACM bound, non-pinned kernel build `#214` accepted, wrong kernel rejected `rc=77` with UDC untouched, slow `adbd` ready taking 18 s, transient FFS bind failures x2 recovering cleanly, permanent FFS bind failures surviving 420 simulated seconds with repeated ACM fallback and backoff capped at 30 s, `adbd` crash auto-recovery without racing `init` with `ctl.stop`, USB disable -> ACM fallback -> re-enable -> FFS reattach, and real `SIGTERM` clean shutdown) plus an extra parameterization/`EXPECTED_KERNEL_RELEASE` check. Assertions fail immediately on `INVARIANT_*` (`INVARIANT_LN_WHILE_BOUND`, `INVARIANT_RM_WHILE_BOUND`, `INVARIANT_BOUND_UNREADY_FFS`) or `BAD_*` (`BAD_UMOUNT_WHILE_LINKED_OR_BOUND`, `BAD_RMDIR_F`, `BAD_LITERAL_NONE_UNBIND`) mock events.
