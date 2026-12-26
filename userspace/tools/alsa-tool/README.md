# Minimal ALSA PCM + Mixer Control Tool (`alsa_tool`)

Freestanding static AArch64 ALSA test utility using direct Linux UAPI ioctls on `/dev/snd/controlC0` and `/dev/snd/pcmC0D*` — no `libasound`, no `tinyalsa`, no libc, and no dynamic linker. It runs in Android bionic shells, recovery, or a minimal Linux initramfs.

## Build

```sh
./build.sh
# Optional custom output path:
OUT=/tmp/alsa_tool ./build.sh
```

Produces a static `EM_AARCH64` ELF named `alsa_tool` (`-Wall -Wextra -Werror`, no `INTERP`, no `DT_NEEDED`). The source also contains an optional `ALSA_MOCK_TEST` host build path (x86_64 syscalls + mock hooks) used for offline unit tests; `build.sh` builds the real AArch64 target.

## Commands

```text
alsa_tool list
alsa_tool get <numid>
alsa_tool info <numid>
alsa_tool set <numid> <v0|enum_label> [v1...]
alsa_tool pcm-info <dev_num>[p|c]
alsa_tool play <dev_num> <rate> <channels> <seconds> <freq_hz>
alsa_tool rec <dev_num> <rate> <channels> <seconds> <out.wav>
```

Output conventions:
- `list` prints one control per line as `numid|TYPE|count|Name` (e.g. `23|BOOLEAN|1|ADDA_DL_CH1 DL1_CH1`).
- `get <numid>` and `set ...` print `numid|TYPE|count|values` (comma-separated; enums print their numeric item index).
- `info <numid>` prints `numid=... type=... access=... count=... min=... max=...`, or for `ENUMERATED` prints every choice index and label (`  0: Open`, `  2: Playback`, ...). Use `info` to discover valid enum labels.
- `set` takes a kernel ALSA `numid` (1-based — tinyalsa's 0-based `mixer_ctl_get_value` index is `numid - 1`). For `ENUMERATED` controls, `set` accepts either an exact enum label string (case-insensitive fallback) such as `Playback` or `DAC`, or a numeric index. For `INTEGER` controls with `count=2`, a single value sets both channels (`set 35 8` sets `8,8`).
- `pcm-info` expects device number plus optional direction suffix: `0p` = `/dev/snd/pcmC0D0p` (playback), `2c` = `/dev/snd/pcmC0D2c` (capture).
- `play` generates a ~ -9.5 dBFS sine wave (`S16_LE`, interleaved) and prints `PLAY_SETUP|...` and `PLAY_DONE|frames=...|target=...|xruns=...|timeouts=...`.
- `rec` writes a 44-byte-header RIFF WAVE `S16_LE` file (header updated with actual bytes on completion) and prints `REC_DONE|bytes=...|expected=...|rate=...|channels=...|xruns=...|timeouts=...`.
- Note: card and PCM numbering are fixed to sound card 0 (`/dev/snd/controlC0`, `/dev/snd/pcmC0D<dev>`), which is the `mt6765-mt6357` card on dandelion.

## Live-verified mixer routes on `mt6765-mt6357` (card 0)

Verified on 6 GB Redmi 9A (`dandelion`, MT6765 + MT6357 codec/PMIC) running Linux 7.3.8. Control names and enum items match kernel `sound/soc/codecs/mt6357.c` (`Line Out Source` items: `Open`, `DACR`, `Playback`, `Test mode`; `Headphone Left/Right Source` items: `Open`, `Line Out`, `DAC`, `Handset`; `PGA L Mux` items: `None`, `AIN0`, `AIN1`, `AIN2`). Numids below are from live `alsa_tool list` on this board — **prefer matching by control name on other builds** and re-check with `alsa_tool list` if numids ever shift.

### 1. Speaker playback (`pcmC0D0p`, 48000 Hz stereo, GPIO 153 amp)

| Numid | Exact control name | Type | Value to set | Enum index / note |
|---|---|---|---|---|
| 23 | `ADDA_DL_CH1 DL1_CH1` | BOOLEAN | `1` | AFE interconnect (mandatory before PCM) |
| 28 | `ADDA_DL_CH2 DL1_CH2` | BOOLEAN | `1` | AFE interconnect (mandatory before PCM) |
| 37 | `Lineout Volume` | INTEGER (2ch) | `8 8` | Range `0..18` (`-10 dB` base + `1 dB`/step -> index 8 = `-2 dB` nominal TLV, index 10 = `0 dB`, index 18 = `+8 dB`); `8` was the live-verified level |
| 47 | `Line Out Source` | ENUMERATED | `Playback` | **enum index 2** (`0` is `Open` = OFF! Do not write `0`.) |
| 40 | `Speaker Switch` | BOOLEAN | `1` | Machine pin switch; also enables speaker amp path |

Commands:
```sh
alsa_tool set 23 1
alsa_tool set 28 1
alsa_tool set 37 8 8
alsa_tool set 47 Playback      # or: set 47 2
alsa_tool set 40 1
alsa_tool play 0 48000 2 2 1000
```

### 2. Main microphone capture (`pcmC0D2c`, 48000 Hz 2ch hardware -> mono in analysis/HAL)

| Numid | Exact control name | Type | Value to set | Enum index / note |
|---|---|---|---|---|
| 1 | `UL1_CH1 ADDA_UL_CH1` | BOOLEAN | `1` | AFE interconnect (mandatory before PCM) |
| 2 | `UL1_CH2 ADDA_UL_CH2` | BOOLEAN | `1` | AFE interconnect (mandatory before PCM) |
| 45 | `Mic Type Mux` | ENUMERATED | `ACC` | enum index `1` (analog microphone) |
| 43 | `PGA L Mux` | ENUMERATED | `AIN0` | enum index `1` (0 is `None`) |
| 39 | `Mic Volume` | INTEGER (2ch) | `3 3` | Range `0..4` (`0..24 dB` in 6 dB steps); `3` = `18 dB` live-verified |
| 42 | `Main Mic Switch` | BOOLEAN | `1` | Machine pin switch (`Main Mic` -> `AIN0`) |

Commands:
```sh
alsa_tool set 1 1
alsa_tool set 2 1
alsa_tool set 45 ACC           # or: set 45 1
alsa_tool set 43 AIN0          # or: set 43 1
alsa_tool set 39 3 3
alsa_tool set 42 1
alsa_tool rec 2 48000 2 2 /tmp/mic.wav
```

### 3. Headphones manual route (`pcmC0D0p`, 3.5 mm jack)

| Numid | Exact control name | Type | Value to set | Enum index / note |
|---|---|---|---|---|
| 23 | `ADDA_DL_CH1 DL1_CH1` | BOOLEAN | `1` | AFE interconnect |
| 28 | `ADDA_DL_CH2 DL1_CH2` | BOOLEAN | `1` | AFE interconnect |
| 40 | `Speaker Switch` | BOOLEAN | `0` | Mute speaker while routing to headphones |
| 35 | `Headphone Volume` | INTEGER (2ch) | `8` (sets `8,8`) | 0 dB reference level — set gain before mux/switch to avoid pop |
| 50 | `Headphone Left Source` | ENUMERATED | `DAC` | enum index `2` (maps `DACL`; exact kernel name has capital **`S`** in `Source`) |
| 49 | `Headphone Right Source` | ENUMERATED | `DAC` | enum index `2` (maps `DACR`; capital **`S`**) |
| 41 | `Headphone Switch` | BOOLEAN | `1` | Machine pin switch |

Commands:
```sh
alsa_tool set 40 0
alsa_tool set 23 1
alsa_tool set 28 1
alsa_tool set 35 8
alsa_tool set 50 DAC           # or: set 50 2
alsa_tool set 49 DAC           # or: set 49 2
alsa_tool set 41 1
```

Note on capitalization: `mt6357.c` registers `Headphone Left Source` and `Headphone Right Source` (capital `S`). Some older scripts used lowercase `Headphone Left source`; `audio_hw.c` in `optional/redroid-stub-hal-audio` handles both spellings by name (with verified `numid` fallback).

## Recommended default routing mechanism: ALSA UCM2

On systems with alsa-lib / UCM support (LineageOS `haretic` / KonstaKANG Lineage 24 which already ship a Lineage audio HAL, and Arch Linux ARM / Linux distributions), use the standard **UCM2 profile** provided in [`../../configs/ucm2/`](../../configs/ucm2/README.md) instead of setting mixer controls manually — UCM's `BootSequence` enables the 4 AFE interconnect switches and its `SectionDevice` sequences apply the verified Speaker / Mic / Headphones routes above.

`alsa_tool` remains useful on minimal initramfs / Android shells without UCM2 (and for offline mixer verification), and `optional/redroid-stub-hal-audio/` is **only** for Redroid/stub-vendor environments whose `/vendor/lib(64)/hw/audio.primary.*.so` are tiny AOSP stubs (~8016 / 11408 bytes) with no LineageOS audio HAL.

## Critical lesson: AFE interconnect mixers vs. codec path controls

Setting codec muxes and `Speaker Switch` / `Main Mic Switch` alone is **not enough** on MT6765 AFE.

- Symptom when AFE interconnects are left off: opening or configuring PCM (`open /dev/snd/pcmC0D0p` / hw_params) fails with **`errno=22 (EINVAL)`**, and dmesg prints:
  ```text
  ASoC: no backend DAIs enabled for Playback_1, possibly missing ALSA mixer-based routing or UCM profile
  ```
- Cause: the `mt6765-mt6357` machine driver (`mt6765-mt6357.c`) uses `COMP_DUMMY()` / codec-less DAI links for FE/BE routing and exposes the AFE interconnect DAPM routes as explicit `BOOLEAN` kcontrols (`ADDA_DL_CH1 DL1_CH1`, `ADDA_DL_CH2 DL1_CH2`, `UL1_CH1 ADDA_UL_CH1`, `UL1_CH2 ADDA_UL_CH2`, etc.). These **AFE interconnect controls are separate from the codec path controls**: codec switches (`Line Out Source`, `Speaker Switch`) connect DAC → pin, while AFE interconnect switches connect the FE PCM DAI (`DL1_CH1`/`DL1_CH2`, `UL1_CH1`/`UL1_CH2`) to the ADDA backend DAIs.
- Rule: enable the AFE interconnect switches **before** opening/configuring the PCM stream (and enable the codec route before opening a stopped stream as well — UCM2 `BootSequence` and `SectionDevice.EnableSequence` in `configs/ucm2/` do exactly this). Without `adda` backend DAIs powered, ASoC refuses FE PCM setup with `-EINVAL`. Conversely, with the AFE interconnects and codec routes set as above, `pcmC0D0p` and `pcmC0D2c` open and run cleanly.

## Speaker amplifier safety (GPIO 153 — do NOT load `aw87390`)

- The Redmi 9A `dandelion` speaker amplifier is a simple mono analog GPIO-controlled amp on **GPIO 153** (compatible `gpio-audio-amp-mono` / `simple-amplifier`, modelled in DT as a `Speaker Amp` aux device wired between codec `Line out` and the `Speaker` pin, driven by `Speaker Switch` DAPM state).
- **Never `insmod aw87390` on this board.** The original Redmi 9A does **not** have an AW87390 I2C smart-amp chip (stock SKU templates list multiple mutually exclusive components). Loading an AW87390 module probes a non-existent I2C device (or worse, pokes another device's address) and is not how GPIO 153 is driven.

## Verified acoustic loopback result

On hardware (`mt6765-mt6357`, 7.3.8) with the speaker and main-mic routes above configured simultaneously:
- Playback: `alsa_tool play 0 48000 2 4 1000` (1 kHz sine on `pcmC0D0p`)
- Concurrent capture: `alsa_tool rec 2 48000 2 2 out.wav` on `pcmC0D2c` (started ~0.6 s into playback)

Analysis of channel 0 (`p1k_ratio`, fraction of mean-square signal energy at the 1 kHz Fourier bin) measured **`0.9922` (99.22% of signal energy at 1 kHz)** — confirming real acoustic coupling from the GPIO 153 speaker amp through the codec playback path into the AIN0 main microphone capture path, with clean PCM streaming and proper mixer state restoration afterwards.

Tip: mixer controls are global to card 0 and persist while the module/driver is loaded. Save `alsa_tool get <numid>` for any controls you touch and restore them after testing.
