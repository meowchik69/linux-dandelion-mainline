#!/bin/sh
# Stage-1 read-only camera sensor ID probe runner (run INSIDE device root shell, POSIX sh).
#
# Environment overrides:
#   MOD_DIR   Directory containing cam_id_probe.ko (default: /data/local/tmp/cam-probe)
#   SLOTS     Optional module slots parameter: all (default) or comma-separated subset
#             of main,sub,macro,depth,af (e.g. SLOTS=main,af)
#   OUT_DIR   Directory where the report text is saved (default: $MOD_DIR)
#
# Prerequisites:
#   1. Running kernel matches cam_id_probe.ko vermagic/ABI, and module builds on 7.3.8.
#   2. Device booted with matching stage-1 camera-probe DTB containing /cam-power-probe
#      (compatible = "t210,cam-power-probe") with sensor LDO supplies, mclk0..3 clocks,
#      reset-gpios[0..3], and optional mclkX-on/off pinctrl states, and i2c-2/i2c-4 enabled.
#   3. NO camera sensor V4L2 drivers loaded (hi1337, gc5035, hi259, ov02b, gc02m1).

MOD_DIR="${MOD_DIR:-/data/local/tmp/cam-probe}"
SLOTS="${SLOTS:-all}"
OUT_DIR="${OUT_DIR:-$MOD_DIR}"

KO="$MOD_DIR/cam_id_probe.ko"
OUT="$OUT_DIR/cam_probe_${SLOTS}.txt"

if [ "$(id -u)" != "0" ]; then
    echo "ERROR: must run as root (su 0 sh ...)" >&2
    exit 1
fi
if [ ! -f "$KO" ]; then
    echo "ERROR: $KO not found (set MOD_DIR to the directory containing cam_id_probe.ko)" >&2
    exit 1
fi
if [ ! -d /sys/firmware/devicetree/base/cam-power-probe ]; then
    echo "ERROR: /cam-power-probe DT node is NOT present. Boot with matching stage-1 camera-probe DTB first." >&2
    exit 1
fi

for m in hi1337 gc5035 hi259 ov02b gc02m1; do
    if grep -q "^${m} " /proc/modules 2>/dev/null; then
        echo "ERROR: sensor module $m is loaded. Refusing to power probe concurrently. rmmod it first." >&2
        exit 1
    fi
done

# Ensure clean state: unload previous instance of THIS probe module only (never -f).
if [ -e /proc/t210_cam_probe ]; then
    rmmod cam_id_probe 2>/dev/null || {
        echo "ERROR: previous cam_id_probe instance could not be removed cleanly" >&2
        exit 1
    }
    sleep 0.1 || true
fi

echo "==> insmod $KO slots=$SLOTS"
insmod "$KO" slots="$SLOTS"
RC=$?
if [ "$RC" != "0" ]; then
    echo "ERROR: insmod failed with exit $RC (see dmesg below)" >&2
    dmesg | tail -n 40
    exit "$RC"
fi

if [ ! -e /proc/t210_cam_probe ]; then
    echo "ERROR: /proc/t210_cam_probe missing after successful insmod" >&2
    exit 1
fi

echo "==> /proc/t210_cam_probe contents (saved to $OUT)"
cat /proc/t210_cam_probe | tee "$OUT"

echo "==> unloading cam_id_probe (power-off cleanup verified)"
rmmod cam_id_probe || {
    echo "WARN: rmmod cam_id_probe failed; check lsmod and dmesg before retrying" >&2
}
echo "==> CAMPROBE dmesg lines in ring buffer:"
dmesg | grep "CAMPROBE" | tail -n 80
