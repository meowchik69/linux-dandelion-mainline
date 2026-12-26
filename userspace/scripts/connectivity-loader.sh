#!/bin/sh
# Clean Wi-Fi / BT / GPS module loader helper for MT6765 Redmi 9A (dandelion) on Linux 7.3.8.
#
# POSIX /bin/sh (works in bash, dash, busybox ash, Android mksh). Root required on device.
#
# Configuration (environment variables, sensible defaults, no hardcoded personal paths):
#   MODULE_DIR       Directory holding the .ko files (default: ./modules)
#   FIRMWARE_DIR     Directory holding CONNSYS firmware files (default: /vendor/firmware)
#   WMT_TIMEOUT      Max seconds to wait for /dev/stpwmt after insmod wmt_drv.ko (default: 15)
#   WMT_WIFI_TIMEOUT Max seconds to wait for /dev/wmtWifi to appear after loading Wi-Fi modules (default: 30)
#   WIFI_ON_TIMEOUT  Max seconds to wait for wlan0 + phy after `printf 1 > /dev/wmtWifi` (default: 30)
#   BT_BDADDR        Public BDADDR to set via BTMGMT on load-bt (default: 22:67:65:00:00:42;
#                    set to "auto" to derive a local unicast address from eMMC CID hash)
#   BT_MGMT_SET_ADDR Path to bt_mgmt_set_addr binary (default: auto-detected next to this script
#                    under ../tools/bt-mgmt-set-addr/, in $MODULE_DIR, or in $PATH)
#   INSMOD           Override insmod command path (default: insmod from PATH)
#   RMMOD            Override rmmod command path (default: rmmod from PATH; used ONLY non-forced
#                    for leaf modules loaded by this invocation on failure — NEVER with -f and
#                    NEVER on wmt_drv or mtk_btif_drv)
#
# Advanced/test overrides (for sandboxed mock testing only — default to real system paths):
#   PROC_MODULES     Default: /proc/modules
#   FW_PATH_FILE     Default: /sys/module/firmware_class/parameters/path
#   STPWMT_NODE      Default: /dev/stpwmt
#   WMT_WIFI_NODE    Default: /dev/wmtWifi
#   NET_CLASS_DIR    Default: /sys/class/net
#   PHY_CLASS_DIR    Default: /sys/class/ieee80211
#   BT_CLASS_DIR     Default: /sys/class/bluetooth
#   GPS_DEV_NODE     Default: /dev/stpgps
#   GPS_EMI_NODE     Default: /dev/gps_emi

set -u

MODULE_DIR="${MODULE_DIR:-./modules}"
FIRMWARE_DIR="${FIRMWARE_DIR:-/vendor/firmware}"
WMT_TIMEOUT="${WMT_TIMEOUT:-15}"
WMT_WIFI_TIMEOUT="${WMT_WIFI_TIMEOUT:-30}"
WIFI_ON_TIMEOUT="${WIFI_ON_TIMEOUT:-30}"
BT_BDADDR="${BT_BDADDR:-22:67:65:00:00:42}"
BT_MGMT_SET_ADDR="${BT_MGMT_SET_ADDR:-}"
INSMOD="${INSMOD:-insmod}"
RMMOD="${RMMOD:-rmmod}"

PROC_MODULES="${PROC_MODULES:-/proc/modules}"
FW_PATH_FILE="${FW_PATH_FILE:-/sys/module/firmware_class/parameters/path}"
STPWMT_NODE="${STPWMT_NODE:-/dev/stpwmt}"
WMT_WIFI_NODE="${WMT_WIFI_NODE:-/dev/wmtWifi}"
NET_CLASS_DIR="${NET_CLASS_DIR:-/sys/class/net}"
PHY_CLASS_DIR="${PHY_CLASS_DIR:-/sys/class/ieee80211}"
BT_CLASS_DIR="${BT_CLASS_DIR:-/sys/class/bluetooth}"
GPS_DEV_NODE="${GPS_DEV_NODE:-/dev/stpgps}"
GPS_EMI_NODE="${GPS_EMI_NODE:-/dev/gps_emi}"

# Track modules loaded by THIS invocation so failure rollback never touches pre-existing modules.
NEW_MODULES=""

log() { echo "[conn-loader] $*"; }
err() { echo "[conn-loader] ERROR: $*" >&2; }

is_loaded() {
    _mod="$1"
    grep -q "^${_mod} " "$PROC_MODULES" 2>/dev/null
}

run_insmod() {
    _ko="$1"
    _name="${_ko%.ko}"
    if is_loaded "$_name"; then
        log "module $_name already loaded; skipping insmod"
        return 0
    fi
    if [ ! -f "$MODULE_DIR/$_ko" ]; then
        err "kernel module file missing: $MODULE_DIR/$_ko"
        return 1
    fi
    log "insmod $MODULE_DIR/$_ko"
    "$INSMOD" "$MODULE_DIR/$_ko"
    _rc=$?
    if [ "$_rc" -ne 0 ]; then
        # Handle race where another actor loaded it concurrently:
        if is_loaded "$_name"; then
            log "module $_name appeared in /proc/modules despite insmod rc=$_rc; continuing"
            return 0
        fi
        err "insmod $_ko failed with rc=$_rc"
        return "$_rc"
    fi
    NEW_MODULES="$_name $NEW_MODULES"
    return 0
}

# Safe leaf-module rollback ONLY (never called on wmt_drv or mtk_btif_drv, never uses -f).
# Never unload wmt_drv with rmmod: its teardown stops WMT kthreads via kthread_stop while STP/BTIF
# IRQ/workqueue contexts can be stuck in uninterruptible D-state, leaving `rmmod` hung in D-state
# (which then also blocks reboot() inside device_shutdown()). Keep wmt_drv resident forever once
# loaded and toggle radios cleanly via /dev/wmtWifi (Wi-Fi) and driver close (BT/GPS) instead.
safe_rmmod_leaf() {
    _m="$1"
    case "$_m" in
        wmt_drv|mtk_btif_drv)
            err "REFUSING to rmmod $_m (core WMT/BTIF modules must stay resident)"
            return 1
            ;;
    esac
    if ! is_loaded "$_m"; then
        return 0
    fi
    log "non-forced rollback rmmod of leaf module $_m (timeout-bounded)"
    if command -v timeout >/dev/null 2>&1; then
        timeout -s 9 20 "$RMMOD" "$_m" 2>/dev/null || \
            err "rmmod $_m failed or timed out (module left loaded; never using -f)"
    else
        "$RMMOD" "$_m" 2>/dev/null || \
            err "rmmod $_m failed (module left loaded; never using -f)"
    fi
    return 0
}

rollback_new_leaf_modules() {
    # Unload ONLY newly loaded non-core leaf modules in reverse order of NEW_MODULES.
    # wmt_chrdev_wifi is left loaded once wlan_drv_gen4m was loaded (it is a dependency of gen4m);
    # even on partial Wi-Fi failure it stays as a harmless resident chardev alongside wmt_drv.
    _prev=""
    for _m in $NEW_MODULES; do
        case "$_m" in
            btmtk_wmt|gps_drv|wlan_drv_gen4m)
                safe_rmmod_leaf "$_m"
                ;;
        esac
        _prev="$_m"
    done
    NEW_MODULES=""
    return 0
}

configure_firmware_path() {
    if [ ! -d "$FIRMWARE_DIR" ]; then
        err "FIRMWARE_DIR '$FIRMWARE_DIR' does not exist"
        return 1
    fi
    if [ -w "$FW_PATH_FILE" ]; then
        printf '%s' "$FIRMWARE_DIR" > "$FW_PATH_FILE" || {
            err "failed writing $FW_PATH_FILE"
            return 1
        }
        log "firmware_class path set to $FIRMWARE_DIR"
    else
        err "$FW_PATH_FILE is not writable; place firmware in a default kernel search dir (e.g. /lib/firmware) or fix permissions"
        return 1
    fi
    # Sanity check that the must-have config file exists (warn loudly if missing).
    if [ ! -f "$FIRMWARE_DIR/WMT_SOC.cfg" ]; then
        err "$FIRMWARE_DIR/WMT_SOC.cfg not found — wmt_drv autolaunch will fail firmware request (-ENOENT)"
        return 1
    fi
    return 0
}

ensure_wmt() {
    # 1) BTIF driver first (wmt_drv depends on btif_* exported symbols).
    run_insmod mtk_btif_drv.ko || return 1

    # 2) Firmware search path MUST be set BEFORE insmod wmt_drv.ko, because
    #    CONFIG_MTK_CONN_WMT_AUTOLAUNCH=y loads WMT_SOC.cfg synchronously in module_init.
    configure_firmware_path || return 1

    # 3) insmod wmt_drv once and leave resident forever.
    run_insmod wmt_drv.ko || return 1

    # 4) wmt_drv module_init returns 0 even when wmt_klaunch_start() fails firmware download.
    #    Therefore /dev/stpwmt appearing within a bounded timeout is the real readiness criterion.
    _i=0
    while [ ! -e "$STPWMT_NODE" ] && [ "$_i" -lt "$WMT_TIMEOUT" ]; do
        sleep 1
        _i=$((_i + 1))
    done
    if [ ! -e "$STPWMT_NODE" ]; then
        err "$STPWMT_NODE did not appear within ${WMT_TIMEOUT}s — WMT launch failed (check firmware path/files in dmesg). Leaving wmt_drv resident (NEVER rmmod wmt_drv)."
        return 1
    fi
    log "WMT ready ($STPWMT_NODE present); wmt_drv left resident"
    return 0
}

load_wifi() {
    ensure_wmt || return 1
    # Proven order on this build: wmt_chrdev_wifi.ko BEFORE wlan_drv_gen4m.ko
    # (wlan_drv_gen4m `depends` includes wmt_chrdev_wifi and wmt_drv).
    run_insmod wmt_chrdev_wifi.ko || return 1
    run_insmod wlan_drv_gen4m.ko || return 1
    log "Wi-Fi modules loaded. Power RF on with: $0 wifi-on"
    return 0
}

find_phy() {
    for _p in "$PHY_CLASS_DIR"/*; do
        [ -d "$_p" ] || continue
        if [ -r "$_p/name" ]; then
            _n="$(cat "$_p/name" 2>/dev/null)"
            if [ -n "$_n" ]; then
                printf '%s\n' "$_n"
                return 0
            fi
        fi
        # Fallback: directory name itself (e.g. phy0) if name attribute not exposed
        printf '%s\n' "${_p##*/}"
        return 0
    done
    return 1
}

maybe_setprop_ready() {
    _val="$1"
    if command -v setprop >/dev/null 2>&1; then
        if setprop vendor.connsys.driver.ready "$_val" >/dev/null 2>&1; then
            log "setprop vendor.connsys.driver.ready $_val"
        else
            log "note: setprop exists but setting vendor.connsys.driver.ready failed (non-fatal on non-Android init)"
        fi
    fi
}

wifi_on() {
    load_wifi || return 1

    # Bounded retry for /dev/wmtWifi to appear (up to WMT_WIFI_TIMEOUT=30s).
    _i=0
    while [ ! -e "$WMT_WIFI_NODE" ] && [ "$_i" -lt "$WMT_WIFI_TIMEOUT" ]; do
        [ "$_i" -eq 0 ] && log "waiting for $WMT_WIFI_NODE to appear (up to ${WMT_WIFI_TIMEOUT}s)..."
        sleep 1
        _i=$((_i + 1))
    done
    if [ ! -e "$WMT_WIFI_NODE" ]; then
        err "$WMT_WIFI_NODE missing after ${WMT_WIFI_TIMEOUT}s wait following wmt_chrdev_wifi.ko load"
        return 1
    fi

    # Retry writing 1 to /dev/wmtWifi a few times in case CONSYS/WMT autolaunch is still settling.
    _try=0
    _on_ok=0
    while [ "$_try" -lt 5 ]; do
        _try=$((_try + 1))
        log "Wi-Fi RF on (attempt $_try/5): printf 1 > $WMT_WIFI_NODE"
        if printf 1 > "$WMT_WIFI_NODE"; then
            _on_ok=1
            break
        fi
        sleep 1
    done
    if [ "$_on_ok" -ne 1 ]; then
        err "writing 1 to $WMT_WIFI_NODE failed after 5 attempts"
        return 1
    fi

    _i=0
    while [ "$_i" -lt "$WIFI_ON_TIMEOUT" ]; do
        if [ -d "$NET_CLASS_DIR/wlan0" ] && find_phy >/dev/null 2>&1; then
            _phy="$(find_phy 2>/dev/null)"
            log "Wi-Fi interface wlan0 and phy ($_phy) are up"
            maybe_setprop_ready yes
            return 0
        fi
        sleep 1
        _i=$((_i + 1))
    done
    err "wlan0 and/or phy did not appear within ${WIFI_ON_TIMEOUT}s after Wi-Fi on (check firmware WIFI_RAM_CODE and dmesg)"
    return 1
}

wifi_off() {
    if [ ! -e "$WMT_WIFI_NODE" ]; then
        err "$WMT_WIFI_NODE does not exist (load Wi-Fi modules first)"
        return 1
    fi
    log "Wi-Fi RF off: printf 0 > $WMT_WIFI_NODE"
    printf 0 > "$WMT_WIFI_NODE" || { err "writing 0 to $WMT_WIFI_NODE failed"; return 1; }
    _i=0
    while [ -d "$NET_CLASS_DIR/wlan0" ] && [ "$_i" -lt 10 ]; do
        sleep 1
        _i=$((_i + 1))
    done
    if [ -d "$NET_CLASS_DIR/wlan0" ]; then
        err "wlan0 still present after 10s following Wi-Fi off"
        return 1
    fi
    log "Wi-Fi powered off cleanly"
    maybe_setprop_ready no
    return 0
}

find_bt_mgmt_tool() {
    if [ -n "$BT_MGMT_SET_ADDR" ]; then
        [ -f "$BT_MGMT_SET_ADDR" ] && [ -x "$BT_MGMT_SET_ADDR" ] && { printf '%s\n' "$BT_MGMT_SET_ADDR"; return 0; }
        return 1
    fi
    _here="$(CDPATH= cd -- "$(dirname -- "$0")" 2>/dev/null && pwd)"
    for _cand in \
        "$_here/../tools/bt-mgmt-set-addr/bt_mgmt_set_addr" \
        "$MODULE_DIR/bt_mgmt_set_addr" \
        "/usr/local/bin/bt_mgmt_set_addr"
    do
        if [ -f "$_cand" ] && [ -x "$_cand" ]; then
            printf '%s\n' "$_cand"
            return 0
        fi
    done
    if command -v bt_mgmt_set_addr >/dev/null 2>&1; then
        command -v bt_mgmt_set_addr
        return 0
    fi
    return 1
}

# Bring up hci<idx> via HCIDEVUP on an unbound HCI_CHANNEL_RAW socket using BlueZ hciconfig
# if present (or btmgmt power on as fallback). bt_mgmt_set_addr --up already issues HCIDEVUP
# directly via ioctl, so tools are best-effort verification/convenience here.
bt_hcidevup_helpers() {
    _hdev="$1"
    if command -v hciconfig >/dev/null 2>&1; then
        log "running: hciconfig $_hdev up"
        hciconfig "$_hdev" up >/dev/null 2>&1 || log "note: hciconfig $_hdev up returned non-zero (may already be UP or powered by mgmt)"
    fi
    if command -v btmgmt >/dev/null 2>&1; then
        # Do NOT send mgmt power on before SET_PUBLIC_ADDR (we only reach here AFTER bt_mgmt_set_addr passed).
        btmgmt --index "${_hdev#hci}" info >/dev/null 2>&1 || true
    fi
}

load_bt() {
    ensure_wmt || return 1
    run_insmod btmtk_wmt.ko || return 1

    # Wait bounded (10s) for an hciX controller to register in /sys/class/bluetooth.
    _i=0
    _hdev_path=""
    while [ "$_i" -lt 10 ]; do
        for _h in "$BT_CLASS_DIR"/hci*; do
            if [ -d "$_h" ]; then _hdev_path="$_h"; break; fi
        done
        [ -n "$_hdev_path" ] && break
        sleep 1
        _i=$((_i + 1))
    done
    if [ -z "$_hdev_path" ]; then
        err "no hci* controller appeared in $BT_CLASS_DIR within 10s after loading btmtk_wmt"
        return 1
    fi
    _hdev="${_hdev_path##*/}"
    _bt_idx="${_hdev#hci}"
    case "$_bt_idx" in
        ''|*[!0-9]*) _bt_idx=0; _hdev="hci0" ;;
    esac
    log "Bluetooth HCI controller registered: $_hdev ($_hdev_path) via btmtk_wmt (BlueZ HCI path)"

    # Standard upstream bring-up (haretic btmtk_wmt commit f2242087b7 design):
    # btmtk_wmt marks controllers with ROM placeholder BDADDR 00:00:46:76:63:01 as
    # HCI_QUIRK_INVALID_BDADDR -> unconfigured, expecting userspace to set a public
    # address via BTMGMT (btmgmt public-addr). Our bt_mgmt_set_addr sends
    # READ_CONFIG_INFO (0x0037) + SET_PUBLIC_ADDR (0x0039) over HCI_CHANNEL_CONTROL and
    # then issues HCIDEVUP on a raw socket (--up).
    # NOTE: this enables standard BlueZ HCI 'hci0', NOT stock Android's proprietary
    # libbluetooth_mtk.so / bt_drv / /dev/stpbt HAL stack (out of scope for this script).
    _tool="$(find_bt_mgmt_tool)" || {
        err "bt_mgmt_set_addr binary not found (set BT_MGMT_SET_ADDR=/path/to/bt_mgmt_set_addr). Build tools/bt-mgmt-set-addr first."
        return 1
    }
    if [ "$BT_BDADDR" = "auto" ] || [ -z "$BT_BDADDR" ]; then
        log "provisioning public BDADDR via BTMGMT (auto-derived local unicast MAC) on $_hdev using $_tool"
        "$_tool" --auto "$_bt_idx" --up
    else
        log "provisioning public BDADDR $BT_BDADDR via BTMGMT on $_hdev using $_tool"
        "$_tool" "$BT_BDADDR" "$_bt_idx" --up
    fi
    _rc=$?
    if [ "$_rc" -ne 0 ]; then
        err "bt_mgmt_set_addr failed on $_hdev with rc=$_rc (controller may still be unconfigured)"
        return 1
    fi

    bt_hcidevup_helpers "$_hdev"
    log "Bluetooth BlueZ setup complete on $_hdev (use hciconfig $_hdev / btmgmt / bluetoothd for BlueZ management)"
    return 0
}

load_gps() {
    ensure_wmt || return 1
    run_insmod gps_drv.ko || return 1
    _i=0
    while [ ! -e "$GPS_DEV_NODE" ] && [ "$_i" -lt 10 ]; do
        sleep 1
        _i=$((_i + 1))
    done
    if [ ! -e "$GPS_DEV_NODE" ]; then
        err "$GPS_DEV_NODE did not appear within 10s after loading gps_drv.ko"
        return 1
    fi
    log "GPS nodes present ($GPS_DEV_NODE; $( [ -e "$GPS_EMI_NODE" ] && echo "$GPS_EMI_NODE present" || echo "$GPS_EMI_NODE not present") )"
    return 0
}

status() {
    echo "kernel release: $(uname -r)"
    echo "MODULE_DIR=$MODULE_DIR"
    echo "FIRMWARE_DIR=$FIRMWARE_DIR"
    if [ -r "$FW_PATH_FILE" ]; then
        echo "firmware_class.path: $(cat "$FW_PATH_FILE" 2>/dev/null)"
    else
        echo "firmware_class.path: <unreadable>"
    fi
    echo "--- loaded modules ---"
    for _m in mtk_btif_drv wmt_drv wmt_chrdev_wifi wlan_drv_gen4m btmtk_wmt gps_drv; do
        if is_loaded "$_m"; then
            echo "  $_m: loaded"
        else
            echo "  $_m: not loaded"
        fi
    done
    echo "--- device/interface nodes ---"
    for _n in "$STPWMT_NODE" "$WMT_WIFI_NODE" "$GPS_DEV_NODE" "$GPS_EMI_NODE" "$NET_CLASS_DIR/wlan0"; do
        if [ -e "$_n" ]; then echo "  $_n: present"; else echo "  $_n: absent"; fi
    done
    _any_bt=0
    for _h in "$BT_CLASS_DIR"/hci*; do
        if [ -d "$_h" ]; then echo "  BT controller: $_h"; _any_bt=1; fi
    done
    [ "$_any_bt" = 1 ] || echo "  BT controller: none in $BT_CLASS_DIR"
    _any_phy=0
    for _p in "$PHY_CLASS_DIR"/*; do
        if [ -d "$_p" ]; then
            if [ -r "$_p/name" ]; then echo "  phy: $_p ($(cat "$_p/name" 2>/dev/null))"; else echo "  phy: $_p"; fi
            _any_phy=1
        fi
    done
    [ "$_any_phy" = 1 ] || echo "  phy: none in $PHY_CLASS_DIR"

    echo "--- firmware files in $FIRMWARE_DIR (names checked, not modified) ---"
    for _fw in WMT_SOC.cfg soc1_0_patch_mcu_1_1_hdr.bin soc1_0_ram_mcu_1_1_hdr.bin \
               soc1_0_ram_wifi_1_1_hdr.bin soc1_0_ram_bt_1_1_hdr.bin WIFI_RAM_CODE_soc1_0_1_1.bin BT_FW.cfg; do
        if [ -f "$FIRMWARE_DIR/$_fw" ]; then
            echo "  $_fw: present"
        else
            echo "  $_fw: MISSING"
        fi
    done
    return 0
}

usage() {
    cat >&2 <<EOF
Usage: $0 <subcommand>

Subcommands:
  load-wifi   Load common WMT + wmt_chrdev_wifi.ko + wlan_drv_gen4m.ko (does not power RF on)
  wifi-on     Ensure Wi-Fi modules loaded, wait up to 30s for /dev/wmtWifi, write 1, wait for wlan0 + phy
              (and setprop vendor.connsys.driver.ready yes if setprop exists)
  wifi-off    'printf 0 > /dev/wmtWifi' (clean Wi-Fi RF power off, leaves modules resident)
  load-bt     Load common WMT + btmtk_wmt.ko, set public BDADDR via BTMGMT (bt_mgmt_set_addr), bring up hciX
  load-gps    Load common WMT + gps_drv.ko (creates /dev/stpgps and /dev/gps_emi)
  status      Read-only status report of modules, nodes, phys, and firmware presence

Environment:
  MODULE_DIR (default ./modules), FIRMWARE_DIR (default /vendor/firmware),
  WMT_TIMEOUT (default 15s), WMT_WIFI_TIMEOUT (default 30s), WIFI_ON_TIMEOUT (default 30s),
  BT_BDADDR (default 22:67:65:00:00:42, or "auto" to derive from eMMC CID hash),
  BT_MGMT_SET_ADDR (default: auto-detect ../tools/bt-mgmt-set-addr/bt_mgmt_set_addr, MODULE_DIR, PATH).
Rule: wmt_drv is NEVER unloaded (rmmod wmt_drv hangs in kthread_stop D-state); rmmod is never run with -f.
EOF
    exit 64
}

[ "$#" -eq 1 ] || usage

case "$1" in
    load-wifi)
        if load_wifi; then exit 0; else _r=$?; rollback_new_leaf_modules; exit "$_r"; fi
        ;;
    wifi-on)
        if wifi_on; then exit 0; else _r=$?; rollback_new_leaf_modules; exit "$_r"; fi
        ;;
    wifi-off)
        if wifi_off; then exit 0; else _r=$?; exit "$_r"; fi
        ;;
    load-bt)
        if load_bt; then exit 0; else _r=$?; rollback_new_leaf_modules; exit "$_r"; fi
        ;;
    load-gps)
        if load_gps; then exit 0; else _r=$?; rollback_new_leaf_modules; exit "$_r"; fi
        ;;
    status)
        status
        exit 0
        ;;
    *)
        usage
        ;;
esac
