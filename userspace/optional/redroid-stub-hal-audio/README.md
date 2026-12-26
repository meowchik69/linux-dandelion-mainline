# 32-bit Android Primary Audio HAL (`DandelionAudioHAL`) — OPTIONAL Redroid / Stub-Vendor Fallback ONLY

> ## ⚠️ WARNING — NOT FOR LINEAGEOS OR NORMAL ANDROID AUDIO HAL BUILDS
>
> **USE THIS DIRECTORY ONLY WHEN `/vendor/lib/hw/audio.primary.*.so` (and/or `/vendor/lib64/hw/audio.primary.*.so`) ARE NON-FUNCTIONAL AOSP STUBS (tiny files around 8016 / 11408 bytes) AND NO LINEAGEOS AUDIO HAL IS PRESENT.**
>
> - **LineageOS 24 (`haretic` and `meowchik69/lineageos24-dandelion-mainline`, KonstaKANG RPi4-based) already ships a complete Lineage AID L audio HAL plus UCM2.** Overwriting their `audio.primary.*.so` with this custom ~60 KB HAL **will conflict with and break their audio stack.**
> - **Default builds and installations MUST NOT install this directory.** Nothing in the default PR build, `connectivity-loader.sh`, or kernel bring-up installs it. Install manually only in a stub-vendor environment (e.g. certain Redroid / minimal AOSP stub vendor images) where the stock vendor audio `.so` is a non-working stub.
> - For LineageOS and Arch Linux ARM, use the standard **ALSA UCM2 configuration** in [`../../configs/ucm2/`](../../configs/ucm2/README.md) instead — zero native HAL conflicts.
> - As an extra guard, `install_audio_hal.py` **refuses to overwrite** an existing non-stub `audio.primary.*.so` (`>= 32768` bytes) unless `--force-non-stub` is explicitly supplied.

Legacy `audio_hw_device_t` primary audio HAL for Xiaomi Redmi 9A (`dandelion`, MT6765 AFE + MT6357 codec) on Android, written in C and driving kernel ALSA card 0 via **tinyalsa statically linked into the `.so`** (no runtime dependency on `libtinyalsa.so`). Located in `optional/redroid-stub-hal-audio/` (source-only; no `.so` binaries included).

## Status

- Cross-compiled with Android NDK clang for `armv7a-linux-androideabi29` and ELF/SONAME verified:
  - `ELF32`, `Machine: ARM` (32-bit ARM, matching 32-bit `/vendor/bin/hw/android.hardware.audio.service` on this vendor image), `Type: DYN`, `SONAME: audio.primary.default.so`.
  - Exports legacy HAL entry points `HMI` and `HAL_MODULE_INFO_SYM`; tinyalsa symbols compiled with `-fvisibility=hidden` (not exported).
  - `DT_NEEDED` restricted to `liblog.so`, `libc.so`, `libm.so`, `libdl.so`.
- `Live Android AudioFlinger/AudioTrack/AudioRecord test: pending hardware run` (to be updated after live hardware verification).

## What the HAL does today (`audio_hw.c`)

- **Log tag**: `DandelionAudioHAL`.
- **Playback**: `/dev/snd/pcmC0D0p` (card 0, device 0), `48000 Hz`, `S16_LE`, `2ch` (`period_size=1024`, `period_count=4`).
- **Capture**: `/dev/snd/pcmC0D2c` (card 0, device 2), `48000 Hz`, `S16_LE`, opened as `2ch` on hardware and downmixed to `1ch` mono in `in_read` when `req_channels == 1` (matching policy profile `AUDIO_CHANNEL_IN_MONO`).
- **Mixer controls**: looked up by name (with alternate-name spellings and verified `numid` fallback) in `k_ctl_specs` — see `tools/alsa-tool/README.md` (relative to the repository root; i.e. `../../../tools/alsa-tool/README.md` from this directory) for the full table and enum meanings.
- **AFE DAPM + codec routing before PCM open**: `apply_output_route` and `apply_mic_route` always enable the AFE interconnect switches (`ADDA_DL_CH1 DL1_CH1`, `ADDA_DL_CH2 DL1_CH2` for playback; `UL1_CH1 ADDA_UL_CH1`, `UL1_CH2 ADDA_UL_CH2` for capture) plus the codec mux/switch controls **before** `pcm_open` on a stopped path, preventing `ASoC: no backend DAIs enabled for Playback_1` / `EINVAL`.
- **Speaker route**: `Lineout Volume=8` (`8,8`), `Line Out Source=Playback` (enum index 2), `Speaker Switch=1`, `Headphone Switch=0`.
- **Headphone route**: mutes speaker first (`Speaker Switch=0`), sets `Headphone Volume=8`, `Headphone Left Source=DAC` (index 2), `Headphone Right Source=DAC` (index 2), `Headphone Switch=1`.
- **Jack / extcon handling (already implemented today)**:
  - Reads `/sys/class/extcon/extcon0/state` (`read_extcon_headphone`) for `HEADPHONE=1` and `MICROPHONE=1` (supplied by `mt6357-accdet` extcon driver).
  - Polls extcon at most once per **500 ms** (`EXTCON_POLL_INTERVAL_MS = 500`) during `out_write` and on routing parameter updates.
  - Switches playback between speaker and headphone (when `out->devices` requests `WIRED_HEADSET`/`WIRED_HEADPHONE` **or** extcon reports `HEADPHONE=1`) by changing mixer controls **without closing or restarting PCM** while streaming.
  - Reports effective device in `out_get_devices`/routing state (`AUDIO_DEVICE_OUT_WIRED_HEADSET` vs `AUDIO_DEVICE_OUT_WIRED_HEADPHONE` vs `AUDIO_DEVICE_OUT_SPEAKER`), using extcon `MICROPHONE=1` (when present) to distinguish headset from headphones-only.
  - **Current limits**: capture input routing (`apply_mic_route`) always selects the built-in main microphone (`Mic Type Mux=ACC`, `PGA L Mux=AIN0`, `Main Mic Switch=1` unless muted) — headset-mic capture switching and inline headset button keys are not implemented in the HAL today. Policy XML still declares `Wired Headset`/`Wired Headphones` output routes and `Built-In Mic,Headset Mic` input sources so AudioPolicy can bind them; playback jack switching works via extcon.

## Directory contents (source only — build outputs are NOT included)

- `audio_hw.c` — HAL implementation (`audio.primary.default.so`).
- `build_hal.py` / `build_hal.sh` / `Makefile` — standalone NDK build scripts (produce `out/audio.primary.default.so` and an identical `out/audio.primary.redroid.so` plus `out/build_report.json`).
- `Android.bp` — Soong build file (`cc_library_shared`, module `audio.primary.default`, `vendor: true`, `relative_install_path: "hw"`, statically compiles `tinyalsa/*.c` in).
- `tinyalsa/` — unmodified AOSP `external/tinyalsa` sources and BSD `NOTICE` (provenance in `SOURCES.md`).
- `aosp-include/` — unmodified AOSP legacy `hardware/audio.h`, `system/audio.h`, etc. headers needed by NDK builds (provenance in `SOURCES.md`).
- `primary_audio_policy_configuration.xml` — primary audio policy fragment (48 kHz PCM_16_BIT stereo output, 48 kHz PCM_16_BIT mono input; routes `Speaker`, `Wired Headset`, `Wired Headphones` from `primary output`, and `Built-In Mic,Headset Mic` to `primary input`).
- `audio-perms.rc` — vendor init `.rc` (`/vendor/etc/init/audio-perms.rc`) setting `chown root audio` and `chmod 0660` on `/dev/snd/controlC0`, `pcmC0D0p`, `pcmC0D1p`, `pcmC0D2c`, `pcmC0D3c` and `chmod 0444` on `/sys/class/extcon/extcon0/state` on boot, on `vendor.audio-hal` running, and on `sys.boot_completed=1`.
- `install_audio_hal.py` — reversible recovery-mode installer/uninstaller for the vendor partition.

## Build with Android NDK (standalone)

Prerequisites: Python 3 and Android NDK (tested with NDK r28-series; `armv7a-linux-androideabi29` target). Set `ANDROID_NDK_HOME` to your NDK root:

```bash
export ANDROID_NDK_HOME=/path/to/android-ndk
./build_hal.sh --clean
# Equivalent direct invocation (also supports --ndk, --clang, --out-dir):
python3 build_hal.py --clean
```

`build_hal.sh` is a thin wrapper that runs `python3 build_hal.py` (use `PYTHON=/path/to/python3` to override interpreter). On Windows Git Bash/MSYS or WSL with a Windows NDK (`clang.exe`), pass `ANDROID_NDK_HOME` pointing to your NDK root (a native Windows NDK path when run under Windows Python, or a WSL-accessible path when run under WSL Python with `wslpath` available) — conversion of script paths to native Windows drive-letter form for `.exe` tools is automatic.

Build artifacts land in `./out/` (relative to this directory):
- `audio.primary.default.so`
- `audio.primary.redroid.so` (byte-identical copy — loaded first when `ro.hardware=redroid`)
- `build_report.json` (ABI/ELF verification details and sha256)

How Android picks the library at runtime: `android.hardware.audio.service` (32-bit ARM here) loads `audio.primary.<ro.hardware>.so` first and falls back to `audio.primary.default.so` (e.g. with `ro.hardware=redroid` it loads `audio.primary.redroid.so` first, falling back to `audio.primary.default.so` — which is why both names are deployed).

Also usable in an AOSP/Soong vendor tree via `Android.bp` (`audio.primary.default`, which uses AOSP's own `libhardware_headers`/`libaudio_system_headers`).

## Deployment (manual ONLY, offline in Recovery, stub-vendor environments ONLY)

**Re-read the top WARNING first.** Do NOT run this on LineageOS (`haretic` / KonstaKANG Lineage 24) or any vendor with a real audio HAL — `install_audio_hal.py` will abort with `T216_NON_STUB_HAL_ABORT` when `audio.primary.default.so` (or `audio.primary.<other>.so`) is `>= 32768` bytes unless you explicitly bypass the guard with `--force-non-stub`. Before running, confirm in recovery or against your extracted vendor image that `ls -l vendor/lib/hw/audio.primary.*.so` shows only tiny stub files (around `8016` / `11408` bytes) and no LineageOS audio HALs.

Never overwrite `/vendor` files live while Android is running with AudioFlinger using them, and do not `remount` `/vendor` read-write on a live system. Use recovery (REC) mode with `install_audio_hal.py` (only invoked explicitly by a human, never by default build scripts):

1. Build first (`./build_hal.sh`) so `out/audio.primary.default.so` and `out/audio.primary.redroid.so` exist.
2. Boot into recovery with ADB root, then run from a host terminal (script never reboots the device, never flashes partitions, and never restarts Android services):
   ```bash
   python3 install_audio_hal.py --src-dir . --adb adb --serial <SERIAL>
   ```
   - `--src-dir` defaults to the script's own directory (where `primary_audio_policy_configuration.xml` and `audio-perms.rc` live). `--payload-dir` optionally overrides where the built `.so` files are taken from (default lookup: `<src-dir>/out`, then `<src-dir>`). `--adb` defaults to `$ADB` or `adb` on `PATH`; `--serial` defaults to `$ANDROID_SERIAL` (omit `-s` when only one device is attached).
   - Uninstall / rollback to original vendor files:
     ```bash
     python3 install_audio_hal.py --src-dir . --uninstall --serial <SERIAL>
     ```
   - Offline verification modes (never touch a phone):
     ```bash
     # Print every adb command without executing anything (even without adb installed):
     python3 install_audio_hal.py --src-dir . --dry-run --serial <SERIAL>

     # Rehearse install/uninstall against a local fake vendor directory:
     python3 install_audio_hal.py --src-dir . --local-root /tmp/fake_vendor_root
     python3 install_audio_hal.py --src-dir . --uninstall --local-root /tmp/fake_vendor_root
     ```
3. Files installed on vendor (`/dev/block/mmcblk0p41`, auto-detects vendor root layout `.` vs `vendor/`):
   - `lib/hw/audio.primary.default.so` (original backed up once to `.t216-orig` — existing backups are never overwritten)
   - `lib/hw/audio.primary.redroid.so`
   - `etc/primary_audio_policy_configuration.xml` (original backed up to `.t216-orig`; parent `audio_policy_configuration.xml` `<xi:include>` is left untouched)
   - `etc/init/audio-perms.rc`
4. Safety properties: stages files in REC `/tmp` tmpfs with `wc -c` size verification (never uses `awk`, which is broken in REC without libc), writes via `.tmp` + atomic `mv -f`, preserves original backups across reinstalls, and strictly verifies `umount` succeeded by grepping `/proc/mounts` (exits non-zero with `T216_UMOUNT_STILL_MOUNTED` if still mounted). Boot Android normally afterwards to let `init` load `.rc` and `vendor.audio-hal` load the new HAL.

## Post-boot smoke checklist (for live hardware run)

1. Check `vendor.audio-hal` service running and logcat `DandelionAudioHAL` lines show selected output route (`SPEAKER` / `HEADPHONE`).
2. Verify `/dev/snd/controlC0` and `pcmC0D0p`/`pcmC0D2c` are `root:audio 0660`.
3. Test `AudioTrack` (speaker 48 kHz stereo tone/music), `AudioRecord` (built-in mic, check 1 kHz/acoustic signal non-silent), and headset plug/unplug (watch `mt6357-accdet` extcon `state` and `DandelionAudioHAL` route switch logs without PCM restart).
