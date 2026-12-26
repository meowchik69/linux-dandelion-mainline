#!/system/bin/sh
# Resilient USB FunctionFS ADB supervisor (composite: dual ACM + FunctionFS ffs.adb).
#
# Usage (root, on device):
#   sh ffs-adb-supervisor.sh daily
# Stops cleanly on HUP / INT / QUIT / PIPE / TERM, unlinks ffs.adb while UDC is unbound,
# and leaves the fallback dual-ACM function bound (never leaves USB permanently unbound
# on clean stop, and never exits permanently on transient bind failures).
#
# Top-of-script configurable parameters (environment variables):
#   FFS_CONFIGFS_ROOT        usb_gadget configfs root (default: /sys/kernel/config/usb_gadget;
#                            on Android where configfs is mounted at /config, pass /config/usb_gadget)
#   FFS_GADGET_NAME          gadget directory name (default: g1)
#                            Gadget dir G = $FFS_CONFIGFS_ROOT/$FFS_GADGET_NAME
#   FFS_CONFIG_NAME          config directory name (default: c.1), must contain acm.usb0 and acm.usb1
#   FFS_MOUNT_DIR            FunctionFS mountpoint (default: /dev/usb-ffs/adb)
#   FFS_MOUNT_OPTS           FunctionFS mount options (default: uid=2000,gid=2000,rmode=0770,fmode=0660,noatime,nosuid,nodev,noexec)
#   FFS_UDC_CLASS_DIR        UDC class dir (default: /sys/class/udc)
#   FFS_UDC_NAME             UDC controller name to bind (default: musb-hdrc.0; set "" to auto-pick single UDC)
#   FFS_IDVENDOR / FFS_IDPRODUCT  expected gadget idVendor/idProduct (default: 0x1d6b / 0x0104)
#   EXPECTED_KERNEL_RELEASE  Exact `uname -r` required (default: "" = accept any 7.3* release and log it)
#   REQUIRE_PREEMPT          1 = require " SMP PREEMPT" in `uname -v` (default: 1; set 0 to skip)
#   FFS_OWN_INIT_GADGET      Set 1 to explicitly allow supervising an init-owned configfs gadget
#                            (default: 0 refuses if sys.usb.configfs=1 so we never fight Android's
#                            own UsbDeviceManager / configfs service on the same gadget tree).
#
# Hardware topology required in configfs (pre-created by DT/init/vendor rc before starting):
#   $G/idVendor, $G/idProduct, $G/UDC (writable)
#   $G/functions/acm.usb0 (port_num=0), $G/functions/acm.usb1 (port_num=1)
#   $C/acm.usb0 -> ../../functions/acm.usb0, $C/acm.usb1 -> ../../functions/acm.usb1
#   Fallback dual-ACM config is bound between FFS attempts; ffs.adb function dir is created by this script.
#
# Kernel-safety invariants (validated offline by test_ffs_adb_supervisor.bash, 9 fault scenarios):
#   1. NEVER bind UDC with ffs.adb linked unless FunctionFS is fully ready (F/ready=1, ep0/ep1/ep2 present,
#      adbd running, sys.usb.ffs.ready=1). Binding an unready FFS fails ffs_do_functionfs_bind (-ENODEV)
#      AFTER usb_ep_autoconfig*() already set ep->claimed=true on the gadget's endpoint pool; a failed
#      bind leaks ep->claimed permanently for that pool and later binds can never claim endpoints.
#   2. NEVER create/remove configfs symlinks or rmdir function instances while UDC is bound.
#      Always unbind first, then unlink, then re-layout-check, then bind.
#   3. Unbind UDC by writing an EMPTY string + newline (`echo "" > UDC` / `udc ''` -> `echo "$1" > "$G/UDC"`),
#      which configfs udc_store trims to "" (unbind). NEVER write the literal string "none".
#   4. On FFS attach failure: unlink ffs.adb while UDC is unbound and bind fallback dual ACM BEFORE
#      sleeping in backoff (5s stepping up to a 30s cap), so USB is never left unbound during backoff
#      and the supervisor NEVER exits permanently on transient bind failure.
#   5. Respect init's own adbd supervision: give `adbd` a 15s grace window to auto-restart and publish
#      FFS descriptors itself BEFORE issuing `setprop ctl.stop adbd` / `setprop ctl.start adbd`.
#   6. Known MUSB side-effect (hardware bring-up note!): rebinding/unbinding the composite gadget on
#      MediaTek MUSB calls tty_hangup() on the ACM serial tty. `tty_hangup` replaces tty->f_op with
#      `hung_up_tty_fops` on all existing open file descriptors of `ttyGS0` (including PID 1's already-open
#      serial console fd). Consequently an init serial console on `ttyGS0` that was opened BEFORE USB
#      bring-up/rebind will NOT resume reading on its old fd (hangup notification to init's poll/read on
#      that fd fails or returns 0). Do NOT run an init serial shell on `ttyGS0` concurrently with USB
#      gadget rebinds on MUSB — use FunctionFS ADB (or UART) as your primary shell instead.

export PATH=/system/bin:/vendor/bin:$PATH
umask 077

FFS_CONFIGFS_ROOT="${FFS_CONFIGFS_ROOT:-/sys/kernel/config/usb_gadget}"
GADGET_NAME="${FFS_GADGET_NAME:-g1}"
CONFIG_NAME="${FFS_CONFIG_NAME:-c.1}"
FFS_MOUNT="${FFS_MOUNT_DIR:-/dev/usb-ffs/adb}"

G="$FFS_CONFIGFS_ROOT/$GADGET_NAME"
C="$G/configs/$CONFIG_NAME"
F="$G/functions/ffs.adb"
L="$C/ffs.adb"
D="$FFS_MOUNT"
U="${FFS_UDC_CLASS_DIR:-/sys/class/udc}"
CTRL="${FFS_UDC_NAME-musb-hdrc.0}"

FFS_MOUNT_OPTS="${FFS_MOUNT_OPTS:-uid=2000,gid=2000,rmode=0770,fmode=0660,noatime,nosuid,nodev,noexec}"
EXPECTED_KERNEL_RELEASE="${EXPECTED_KERNEL_RELEASE:-}"
REQUIRE_PREEMPT="${REQUIRE_PREEMPT:-1}"
FFS_OWN_INIT_GADGET="${FFS_OWN_INIT_GADGET:-0}"
FFS_IDVENDOR="${FFS_IDVENDOR:-0x1d6b}"
FFS_IDPRODUCT="${FFS_IDPRODUCT:-0x0104}"

created=0 linked=0 mounted=0 interrupted=0
phase=init

note() {
    echo "FFS_ADB_SUP $*" > /dev/kmsg 2>/dev/null || true
}

attr() {
    [ -f "$1" ] && [ ! -L "$1" ] && IFS= read -r val < "$1" && [ "$val" = "$2" ]
}

points() {
    [ -L "$1" ] && [ -d "$2" ] && [ ! -L "$2" ] && [ "$(readlink -f "$1")" = "$2" ]
}

layout() {
    for port in 0 1; do
        points "$C/acm.usb$port" "$G/functions/acm.usb$port" &&
            attr "$G/functions/acm.usb$port/port_num" "$port" || return 1
    done
    for path in "$G/configs"/* "$G/functions"/* "$C"/*; do
        [ -e "$path" ] || [ -L "$path" ] || continue
        case "$path" in
            "$C"|"$G/functions/acm.usb0"|"$G/functions/acm.usb1"|"$C/acm.usb0"|"$C/acm.usb1") continue ;;
            "$F") continue ;;
            "$L") [ "$linked" = 1 ] && points "$L" "$F" && continue ;;
            "$C"/*) [ -L "$path" ] || continue ;;
        esac
        return 1
    done
    return 0
}

kernel_release_ok() {
    _rel="$(uname -r)"
    if [ -n "$EXPECTED_KERNEL_RELEASE" ]; then
        [ "$_rel" = "$EXPECTED_KERNEL_RELEASE" ] || {
            note "kernel_release_reject release=$_rel expected=$EXPECTED_KERNEL_RELEASE"
            return 1
        }
        note "kernel_release_ok release=$_rel (exact EXPECTED_KERNEL_RELEASE)"
    else
        case "$_rel" in
            7.3*) ;;
            *) note "kernel_release_reject release=$_rel (not 7.3*; set EXPECTED_KERNEL_RELEASE to override)"; return 1 ;;
        esac
        note "kernel_release_ok release=$_rel (matched 7.3*; EXPECTED_KERNEL_RELEASE unset)"
    fi
    return 0
}

preflight() {
    [ "$(id -u)" = 0 ] || return 1
    kernel_release_ok || return 1
    if [ "$REQUIRE_PREEMPT" = 1 ]; then
        case "$(uname -v)" in '#'*' SMP PREEMPT'*) ;; *) note preflight_fail_no_preempt; return 1 ;; esac
    fi
    [ -d "$G" ] && [ "$(readlink -f "$G")" = "$G" ] && [ -w "$G/UDC" ] || return 1
    case "$(stat -f -c %t "$G")" in 62656570|0x62656570) ;; *) return 1 ;; esac
    if [ -z "$CTRL" ]; then
        set -- "$U"/*
        [ "$#" = 1 ] && [ -d "$1" ] || return 1
        CTRL="${1##*/}"
        note "auto_selected_udc $CTRL"
    fi
    set -- "$U"/*
    [ "$#" = 1 ] && [ "$1" = "$U/$CTRL" ] && [ -d "$1" ] || return 1
    attr "$G/idVendor" "$FFS_IDVENDOR" && attr "$G/idProduct" "$FFS_IDPRODUCT" && layout
}

# Write UDC name (or empty newline when $1 is '') and verify resulting UDC attribute value.
udc() {
    echo "$1" > "$G/UDC" && attr "$G/UDC" "$1"
}

service_state() { [ "$(getprop init.svc.adbd)" = "$1" ]; }

service_change() {
    setprop "ctl.$1" adbd || return 1
    for _p in 1 2 3 4 5; do
        service_state "$2" && return 0
        sleep 1 || return 1
    done
    service_state "$2"
}

ready() {
    attr "$F/ready" 1 && [ -e "$D/ep0" ] && [ -e "$D/ep1" ] && [ -e "$D/ep2" ] &&
        service_state running && [ "$(getprop sys.usb.ffs.ready)" = 1 ]
}

owns_mount() {
    while read -r src dest fs tail; do
        if [ "$dest" = "$D" ]; then
            [ "$src:$fs" = adb:functionfs ] || return 1
            return 0
        fi
    done < /proc/self/mounts
    return 1
}

adb_enabled() {
    [ -z "$(getprop sys.powerctl)" ] || return 1
    case "$(getprop sys.usb.adb.disabled)" in ''|0|false) ;; *) return 1 ;; esac
    case ",$(getprop sys.usb.config)," in *,adb,*) return 0 ;; *) return 1 ;; esac
}

pause_secs() {
    _n=$1
    while [ "$_n" -gt 0 ] && [ "$interrupted" = 0 ]; do
        sleep 1 || return 1
        _n=$((_n - 1))
    done
    [ "$interrupted" = 0 ]
}

ensure_unbound() {
    if attr "$G/UDC" "$CTRL"; then
        udc '' || return 1
    fi
    attr "$G/UDC" ''
}

safe_unlink_ffs() {
    if [ -L "$L" ]; then
        ensure_unbound || return 1
        points "$L" "$F" || return 1
        rm "$L" || return 1
    fi
    linked=0
    return 0
}

bind_acm_fallback() {
    phase=acm_fallback
    safe_unlink_ffs || return 1
    ensure_unbound || return 1
    layout || return 1
    udc "$CTRL" || return 1
    note acm_fallback_bound
}

mount_ffs_once() {
    if ! owns_mount; then
        [ ! -L "${D%/*}" ] && [ ! -L "$D" ] || return 1
        if [ ! -d "${D%/*}" ]; then mkdir -m 0755 "${D%/*}" || return 1; fi
        if [ ! -d "$D" ]; then mkdir -m 0755 "$D" || return 1; fi
        mount -t functionfs -o "$FFS_MOUNT_OPTS" adb "$D" || return 1
    fi
    mounted=1
    owns_mount && [ -e "$D/ep0" ]
}

restart_adbd() {
    service_change stop stopped || return 1
    service_change start running || return 1
}

prepare_ffs() {
    phase=prepare_ffs
    [ "$interrupted" = 0 ] && adb_enabled || return 1
    # Never fight Android's own init/UsbDeviceManager configfs gadget unless explicitly told to own it.
    if [ "$FFS_OWN_INIT_GADGET" != 1 ] && [ "$(getprop sys.usb.configfs)" = 1 ]; then
        return 1
    fi
    preflight || return 1
    ensure_unbound || return 1

    if [ ! -d "$F" ]; then
        mkdir "$F" || return 1
    fi
    created=1
    mount_ffs_once || return 1

    # 1) Grace period (15s): allow init/adbd to finish its own auto-restart without racing it.
    _g=0
    while [ "$_g" -lt 15 ]; do
        ready && break
        [ "$interrupted" = 0 ] || return 1
        sleep 1 || return 1
        _g=$((_g + 1))
    done

    # 2) Still not ready after grace window: restart adbd cleanly and allow up to 30s for descriptors.
    if ! ready; then
        restart_adbd || return 1
        _g=0
        while [ "$_g" -lt 30 ]; do
            ready && break
            [ "$interrupted" = 0 ] || return 1
            sleep 1 || return 1
            _g=$((_g + 1))
        done
    fi
    ready && adb_enabled
}

attach_ffs() {
    prepare_ffs || return 1
    [ "$interrupted" = 0 ] && adb_enabled || return 1
    ensure_unbound || return 1
    layout || return 1
    if [ ! -L "$L" ]; then
        ln -sn "$F" "$L" || return 1
    fi
    linked=1
    points "$L" "$F" && ready || return 1
    udc "$CTRL" || return 1
    phase=active
    note ffs_attached
}

teardown_ffs() {
    safe_unlink_ffs || return 1
    if [ "$mounted" = 1 ]; then
        ensure_unbound || return 1
        owns_mount && umount "$D" || return 1
        mounted=0
        if [ "$created" = 1 ]; then
            rmdir "$F" 2>/dev/null && created=0 || true
        fi
    fi
    # Leave dual-ACM bound so USB controller is never left unbound on clean daemon stop.
    layout || return 1
    ensure_unbound && udc "$CTRL" || return 1
    service_state running || service_change start running || return 1
    return 0
}

daily_supervise() {
    _fail_streak=0
    _backoff=5
    while [ "$interrupted" = 0 ]; do
        if ! adb_enabled; then
            if [ -L "$L" ] || ! attr "$G/UDC" "$CTRL"; then
                bind_acm_fallback || true
            fi
            pause_secs 5 || break
            continue
        fi

        # Healthy bound FFS: just monitor (zero churn).
        if attr "$G/UDC" "$CTRL" && [ -L "$L" ] && points "$L" "$F" && ready; then
            phase=active
            pause_secs 3 || break
            continue
        fi

        # UDC dropped but descriptors still valid: fast rebind without restarting adbd.
        if [ -L "$L" ] && points "$L" "$F" && ready; then
            if ensure_unbound && layout && udc "$CTRL"; then
                note fast_rebound
                _fail_streak=0
                _backoff=5
                continue
            fi
        fi

        if attach_ffs; then
            _fail_streak=0
            _backoff=5
            continue
        fi

        _fail_streak=$((_fail_streak + 1))
        note "attach_failed streak=$_fail_streak backoff=${_backoff}s"
        bind_acm_fallback || true
        if [ "$_fail_streak" -ge 3 ] && [ "$mounted" = 1 ]; then
            # Give adbd a clean slate on repeated failures (unbound, L unlinked).
            ensure_unbound && restart_adbd || true
            bind_acm_fallback || true
            _fail_streak=0
        fi
        pause_secs "$_backoff" || break
        _backoff=$((_backoff + 5))
        [ "$_backoff" -le 30 ] || _backoff=30
    done
}

main() {
    [ "$#" = 1 ] || exit 64
    mode=$1
    case "$mode" in
        daily)
            preflight || { note preflight_fail; exit 77; }
            trap 'interrupted=1' HUP INT TERM
            trap 'interrupted=1' QUIT PIPE
            daily_supervise
            trap '' HUP INT TERM QUIT PIPE
            teardown_ffs || true
            note daemon_exit_clean
            exit 0
            ;;
        *) exit 64 ;;
    esac
}

main "$@"
