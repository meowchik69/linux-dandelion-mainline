#!/usr/bin/env bash
# Flat, self-contained fault-injection mock tests for ffs-adb-supervisor.sh.
# Safe to run as an unprivileged user (e.g. nobody) in a Linux/WSL environment:
# all fixtures live in a private mktemp directory under /tmp and are removed on exit.
# Never touches real USB/configfs/adbd.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd)
script_path="$here/ffs-adb-supervisor.sh"
if [[ ! -f $script_path ]]; then
    echo "Cannot find ffs-adb-supervisor.sh in $here" >&2
    exit 2
fi

script=$(cat "$script_path")
script=${script%$'\nmain "$@"'}
script=${script//\/proc\/self\/mounts/\$fixture\/mounts}
if [[ $script == *'main "$@"'* ]]; then
    echo "Failed to strip trailing main \"\$@\" from supervisor script" >&2
    exit 2
fi

scratch=$(mktemp -d /tmp/ffs-adb-test.XXXXXXXX)
keep_scratch=1
cleanup() {
    if [[ $keep_scratch = 0 && -d $scratch && $scratch == /tmp/ffs-adb-test.* ]]; then
        rm -rf -- "$scratch"
    else
        echo "Scratch kept for inspection: $scratch" >&2
    fi
}
trap cleanup EXIT

# Source script FIRST so our mock functions below override the script's functions cleanly.
source <(printf '%s\n' "$script")
PATH=/usr/bin:/bin

fixture=''
scenario=''
clock=0
state=running
prop=0
ready_at=0
ready_delay=0
usb_disabled=0
bind_adb_attempts=0
active_seconds=0
interrupted=0
kernel_ver='#212'
fake_release='7.3.8-userxd+'

record() { printf '%s %s\n' "$clock" "$1" >> "$fixture/events"; }
note() { printf '%s NOTE %s\n' "$clock" "$*" >> "$fixture/notes"; }
id() { echo 0; }
uname() {
    case "$1" in
        -r) echo "$fake_release" ;;
        -v) echo "$kernel_ver SMP PREEMPT" ;;
    esac
}
stat() { echo 62656570; }
sync() { :; }
store_udc() { printf '%s\n' "$1" > "$G/UDC"; }

refresh_ready() {
    [[ $state == running && -e $D/ep0 ]] || return 0
    if (( clock >= ready_at )); then
        [[ -e $F/ready ]] && printf '1\n' > "$F/ready"
        prop=1
        : > "$D/ep1"; : > "$D/ep2"
    fi
    return 0
}

on_clock_tick() {
    case $scenario in
        normal-attach|kernel-214-accepted|env-parameterization-and-exact-release)
            (( clock >= 60 )) && interrupted=1 ;;
        signal-real-kill)
            (( clock >= 40 )) && kill -TERM "$BASHPID" ;;
        slow-ready-18s|transient-bind-fail-2)
            (( clock >= 160 )) && interrupted=1 ;;
        bind-always-fail-acm-fallback)
            (( clock >= 420 )) && interrupted=1 ;;
        adbd-crash-autorecover)
            if (( clock == 120 )); then
                record ev-crash
                state=stopped; prop=0; ready_at=999999
                [[ -e $F/ready ]] && printf '0\n' > "$F/ready"
                command rm -f -- "$D/ep1" "$D/ep2"
                store_udc ''
            elif (( clock == 124 )); then
                record ev-autorestart
                state=running
                ready_at=$((clock + 4))
                [[ -e $F/ready ]] && printf '0\n' > "$F/ready"
                prop=0
            elif (( clock >= 200 )); then
                interrupted=1
            fi ;;
        usb-disable-then-reenable)
            if (( clock == 100 )); then usb_disabled=1; record ev-disable
            elif (( clock == 140 )); then usb_disabled=0; record ev-reenable
            elif (( clock >= 200 )); then interrupted=1; fi ;;
    esac

    if [[ ${phase:-} == active && -L $L && $(<"$G/UDC") == "$CTRL" && $state == running ]]; then
        active_seconds=$((active_seconds + 1))
    fi
    printf '%s\n' "$active_seconds" > "$fixture/active_seconds"
}

sleep() {
    local dur=${1:-1} i
    [[ $dur =~ ^[0-9]+$ ]] || dur=1
    for (( i=0; i<dur; i++ )); do
        clock=$((clock + 1))
        on_clock_tick
        refresh_ready
        (( interrupted != 0 )) && return 0
    done
    return 0
}

getprop() {
    case $1 in
        sys.boot_completed) echo 1 ;;
        init.svc.adbd) echo "$state" ;;
        sys.usb.ffs.ready) echo "$prop" ;;
        sys.usb.adb.disabled) echo "$usb_disabled" ;;
        sys.usb.config) [[ $usb_disabled == 1 ]] && echo none || echo adb ;;
        sys.usb.configfs) echo 0 ;;
        sys.powerctl) echo '' ;;
        *) echo '' ;;
    esac
}

setprop() {
    [[ $# == 2 && $2 == adbd ]] || { record "BAD_SETPROP $*"; return 92; }
    case $1 in
        ctl.stop)
            record ctl.stop
            state=stopped; prop=0
            [[ -e $F/ready ]] && printf '0\n' > "$F/ready"
            command rm -f -- "$D/ep1" "$D/ep2"
            if [[ $(<"$G/UDC") == "$CTRL" && -L $L ]]; then store_udc ''; fi
            ;;
        ctl.start)
            record ctl.start
            state=running
            ready_at=$((clock + ready_delay))
            if [[ -e $D/ep0 && $ready_delay == 0 ]]; then
                [[ -e $F/ready ]] && printf '1\n' > "$F/ready"
                prop=1
                : > "$D/ep1"; : > "$D/ep2"
            fi
            ;;
        *) return 93 ;;
    esac
    return 0
}

mkdir() {
    local last=${!#}
    [[ $last == "$fixture"/* ]] || { record "UNSAFE_MKDIR $*"; return 94; }
    if [[ $1 == -m ]]; then command mkdir -p "$last" || return 1; else command mkdir "$@" || return 1; fi
    if [[ $1 == "$F" ]]; then printf '0\n' > "$F/ready"; record instance_create; fi
    return 0
}

rmdir() {
    [[ $1 == "$fixture"/* ]] || { record "UNSAFE_RMDIR $*"; return 95; }
    if [[ $1 == "$F" ]]; then
        if [[ -L $L || -e $D/ep0 ]]; then record "BAD_RMDIR_F"; return 96; fi
        command rm -f -- "$F/ready"
    fi
    command rmdir "$1"
}

mount() {
    [[ $1 == -t && $2 == functionfs && $3 == -o && $5 == adb && $6 == "$D" ]] || { record "BAD_MOUNT $*"; return 97; }
    [[ -d $F ]] || return 1
    echo "adb $D functionfs rw 0 0" >> "$fixture/mounts"
    : > "$D/ep0"
    record mount
}

umount() {
    [[ $1 == "$D" ]] || return 98
    if [[ -L $L || -n $(<"$G/UDC") ]]; then
        record "BAD_UMOUNT_WHILE_LINKED_OR_BOUND"
        return 98
    fi
    command rm -f -- "$D/ep0" "$D/ep1" "$D/ep2"
    : > "$fixture/mounts"
    record umount
}

ln() {
    [[ $# == 3 && $1 == -sn && $2 == "$F" && $3 == "$L" ]] || { record "BAD_LN $*"; return 99; }
    if [[ -n $(<"$G/UDC") ]]; then record "INVARIANT_LN_WHILE_BOUND"; return 99; fi
    command ln "$@" || return 1
    record link
}

rm() {
    [[ $# == 1 && $1 == "$L" ]] || { record "BAD_RM $*"; return 100; }
    if [[ -n $(<"$G/UDC") ]]; then record "INVARIANT_RM_WHILE_BOUND"; return 100; fi
    command rm -- "$1" || return 1
    record unlink
}

# Intercept UDC writes so unbind with '' (empty newline) is recorded and NEVER writes literal "none".
# The script calls its own `udc()` helper; we override it below to model kernel configfs `udc_store`
# (which trims a trailing newline and unbinds on an empty string).

udc() {
    local cur
    cur=$(<"$G/UDC")
    if [[ -z $1 ]]; then
        [[ $cur == "$CTRL" ]] || { record "BAD_UNBIND cur=$cur"; return 101; }
        record unbind
        store_udc ''
        return 0
    fi
    [[ $1 != none ]] || { record "BAD_LITERAL_NONE_UNBIND"; return 101; }
    [[ $1 == "$CTRL" ]] || return 101
    if [[ -L $L ]]; then
        if [[ $(<"$F/ready") != 1 || $prop != 1 || $state != running || ! -e $D/ep1 || ! -e $D/ep2 ]]; then
            record INVARIANT_BOUND_UNREADY_FFS
            return 102
        fi
        bind_adb_attempts=$((bind_adb_attempts + 1))
        record bind-adb-try-$bind_adb_attempts
        case $scenario in
            transient-bind-fail-2)
                if (( bind_adb_attempts <= 2 )); then record bind-adb-fail; return 1; fi ;;
            bind-always-fail-acm-fallback)
                record bind-adb-fail; return 1 ;;
        esac
        store_udc "$CTRL"
        record bind-adb-ok
        return 0
    else
        record bind-acm
        store_udc "$CTRL"
        return 0
    fi
}

fail() {
    echo "FAIL [$1]: $2" >&2
    echo '--- events ---' >&2; cat "$fixture/events" >&2 || true
    echo '--- notes ---' >&2; cat "$fixture/notes" >&2 || true
    echo '--- stderr ---' >&2; cat "$fixture/stderr" >&2 || true
    exit 1
}

pass_count=0
run_case() {
    local name=$1
    scenario=$name
    kernel_ver='#212'; ready_delay=0; fake_release='7.3.8-userxd+'
    EXPECTED_KERNEL_RELEASE=''
    REQUIRE_PREEMPT='1'
    FFS_MOUNT_OPTS='uid=2000,gid=2000,rmode=0770,fmode=0660,noatime,nosuid,nodev,noexec'
    FFS_IDVENDOR='0x1d6b'
    FFS_IDPRODUCT='0x0104'
    FFS_OWN_INIT_GADGET='0'

    # Select gadget/config/mount layout (default generic names, or custom for env override test).
    local gadget_name='g1' config_name='c.1' mount_rel='dev/usb-ffs/adb' custom_root=''
    case $name in
        kernel-214-accepted) kernel_ver='#214' ;;
        wrong-kernel) fake_release='6.12.0' ;;
        slow-ready-18s) ready_delay=18 ;;
        env-parameterization-and-exact-release)
            gadget_name='g_custom'; config_name='c.custom'; mount_rel='custom/ffs/adb'
            custom_root='AUTO'
            EXPECTED_KERNEL_RELEASE='7.3.8-custom+'
            fake_release='7.3.8-custom+'
            ;;
    esac
    clock=0; state=running; prop=0; ready_at=0; usb_disabled=0
    bind_adb_attempts=0; active_seconds=0; interrupted=0
    created=0; linked=0; mounted=0; phase=init

    fixture=$scratch/$name
    [[ $custom_root == AUTO ]] && custom_root="$fixture/usb_gadget_alt"
    local groot="${custom_root:-$fixture/usb_gadget}"
    FFS_CONFIGFS_ROOT="$groot"
    FFS_MOUNT="$fixture/$mount_rel"
    G="$groot/$gadget_name"
    C="$G/configs/$config_name"
    F="$G/functions/ffs.adb"
    L="$C/ffs.adb"
    D="$FFS_MOUNT"
    U="$fixture/udc"
    CTRL=musb-hdrc.0

    command mkdir -p "$C/strings" "$U/$CTRL" "$fixture/dev"
    : > "$fixture/mounts"; : > "$fixture/events"; : > "$fixture/notes"
    store_udc "$CTRL"
    echo 0x1d6b > "$G/idVendor"; echo 0x0104 > "$G/idProduct"
    for p in 0 1; do
        command mkdir -p "$G/functions/acm.usb$p"
        echo "$p" > "$G/functions/acm.usb$p/port_num"
        command ln -s "../../functions/acm.usb$p" "$C/acm.usb$p"
    done

    echo 0 > "$fixture/active_seconds"
    (
        set +u
        trap 'interrupted=1' HUP INT TERM
        main daily
    ) > "$fixture/stdout" 2> "$fixture/stderr"
    local rc=$?
    local active_s events
    active_s=$(cat "$fixture/active_seconds")
    events=$(cat "$fixture/events")

    if grep -q -E 'INVARIANT_|BAD_' <<< "$events"; then
        fail "$name" "invariant violation: $(grep -E 'INVARIANT_|BAD_' <<< "$events" | head -3)"
    fi

    case $name in
        normal-attach)
            [[ $rc == 0 ]] || fail "$name" "expected rc=0 got $rc"
            grep -q 'bind-adb-ok' <<< "$events" || fail "$name" "no bind-adb-ok"
            (( active_s >= 10 )) || fail "$name" "active_seconds=$active_s < 10"
            [[ ! -d $F ]] || fail "$name" "F instance not removed on clean teardown"
            ;;
        kernel-214-accepted)
            [[ $rc == 0 ]] || fail "$name" "rc=$rc on #214"
            grep -q 'bind-adb-ok' <<< "$events" || fail "$name" "did not attach on #214"
            ;;
        wrong-kernel)
            [[ $rc == 77 ]] || fail "$name" "expected preflight refusal rc=77 got $rc"
            [[ $(<"$G/UDC") == "$CTRL" ]] || fail "$name" "UDC changed on wrong kernel"
            ;;
        slow-ready-18s)
            grep -q 'bind-adb-ok' <<< "$events" || fail "$name" "failed to attach when ready took 18s"
            [[ $rc == 0 ]] || fail "$name" "rc=$rc"
            ;;
        transient-bind-fail-2)
            grep -q 'bind-adb-fail' <<< "$events" || fail "$name" "injected failures not triggered"
            grep -q 'bind-adb-ok' <<< "$events" || fail "$name" "did not recover after 2 bind failures"
            [[ $rc == 0 ]] || fail "$name" "daemon exited early on transient bind failure (rc=$rc)"
            ;;
        bind-always-fail-acm-fallback)
            grep -q 'bind-adb-fail' <<< "$events" || fail "$name" "no failed FFS binds"
            local acm_cnt
            acm_cnt=$(grep -c 'bind-acm' <<< "$events")
            (( acm_cnt >= 5 )) || fail "$name" "expected repeated ACM fallback (>=5) while alive, got $acm_cnt"
            [[ $rc == 0 ]] || fail "$name" "rc=$rc (daemon must survive 420s of FFS bind failures)"
            ;;
        adbd-crash-autorecover)
            awk -v evs="$events" 'BEGIN{
                n=split(evs, a, "\n"); cs=0; reb=0; stp=0;
                for(i=1;i<=n;i++){
                    split(a[i], f, " "); t=f[1]+0;
                    if(a[i] ~ /ev-crash/) cs=1;
                    if(cs && a[i] ~ /bind-adb-ok/) reb++;
                    if(t>=120 && t<=145 && a[i] ~ /ctl\.stop/) stp++;
                }
                if(reb < 1) exit 1;
                if(stp > 0) exit 2;
            }' || fail "$name" "no post-crash rebind, or raced init auto-restart with ctl.stop"
            ;;
        usb-disable-then-reenable)
            awk -v evs="$events" 'BEGIN{
                d=0; ac=0; r=0; ff=0; n=split(evs, a, "\n");
                for(i=1;i<=n;i++){
                    if(a[i] ~ /ev-disable/) d=1;
                    if(d && !r && a[i] ~ /bind-acm/) ac++;
                    if(a[i] ~ /ev-reenable/) r=1;
                    if(r && a[i] ~ /bind-adb-ok/) ff++;
                }
                if(ac < 1 || ff < 1) exit 1;
            }' || fail "$name" "disable->ACM or re-enable->FFS transition missing"
            [[ $rc == 0 ]] || fail "$name" "rc=$rc"
            ;;
        env-parameterization-and-exact-release)
            [[ $rc == 0 ]] || fail "$name" "expected rc=0 got $rc"
            grep -q 'bind-adb-ok' <<< "$events" || fail "$name" "custom gadget/config/mount layout did not attach"
            grep -q 'kernel_release_ok release=7.3.8-custom+ (exact EXPECTED_KERNEL_RELEASE)' "$fixture/notes" || \
                fail "$name" "EXPECTED_KERNEL_RELEASE exact match was not logged"
            [[ ! -d $F ]] || fail "$name" "custom F not removed on clean teardown"
            # Also verify EXPECTED_KERNEL_RELEASE rejects a non-matching 7.3 kernel with rc=77:
            fake_release='7.3.8-other+'
            preflight && fail "$name" "preflight accepted non-matching EXPECTED_KERNEL_RELEASE"
            fake_release='7.3.9'
            preflight && fail "$name" "preflight accepted 7.3.9 when EXPECTED_KERNEL_RELEASE set"
            fake_release='6.12.0'
            EXPECTED_KERNEL_RELEASE=''
            preflight && fail "$name" "preflight accepted 6.12.0 when EXPECTED_KERNEL_RELEASE unset"
            fake_release='7.3.9'
            preflight || fail "$name" "preflight rejected 7.3.9 when EXPECTED_KERNEL_RELEASE unset (7.3* rule)"
            ;;
    esac

    if [[ $name != wrong-kernel ]]; then
        [[ $(<"$G/UDC") == "$CTRL" ]] || fail "$name" "final UDC not bound to dual-ACM: '$(<"$G/UDC")'"
        [[ ! -L $L ]] || fail "$name" "final ffs.adb symlink still linked"
    fi

    pass_count=$((pass_count + 1))
    echo "PASS $name (rc=$rc, active_s=$active_s, events=$(wc -l <<< "$events"))"
}

# Clear inherited env vars that could leak into core 9 scenarios.
unset FFS_CONFIGFS_ROOT FFS_GADGET_NAME FFS_CONFIG_NAME FFS_MOUNT_DIR FFS_UDC_CLASS_DIR FFS_UDC_NAME \
      FFS_IDVENDOR FFS_IDPRODUCT EXPECTED_KERNEL_RELEASE REQUIRE_PREEMPT FFS_MOUNT_OPTS FFS_OWN_INIT_GADGET

core_scenarios="normal-attach kernel-214-accepted wrong-kernel slow-ready-18s transient-bind-fail-2 bind-always-fail-acm-fallback adbd-crash-autorecover usb-disable-then-reenable signal-real-kill"
core_count=0
for s in $core_scenarios; do
    run_case "$s"
    core_count=$((core_count + 1))
done

keep_scratch=0
echo "ALL $core_count RESILIENT ADB SCENARIOS PASSED"

# Extra (10th) non-counted scenario proving new env parameterization & EXPECTED_KERNEL_RELEASE semantics.
run_case "env-parameterization-and-exact-release"
