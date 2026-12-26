# ALSA UCM2 configuration for dandelion (`mt6765-mt6357`)

Standard `Syntax 4` ALSA Use Case Manager v2 configuration for Xiaomi Redmi 9A (`dandelion`, MT6765 AFE + MT6357 codec, GPIO 153 mono speaker amplifier). This is the **recommended default audio userspace configuration** for LineageOS (`haretic` / KonstaKANG `lineageos24-dandelion-mainline`, which ship their own Lineage AID L audio HAL + UCM2) and for Arch Linux ARM / any Linux distro running alsa-lib with UCM2.

## Files

- `conf.d/mt6765-mt6357/dandelion.conf` — card-level UCM entry. Matches sound card driver name `mt6765-mt6357` (kernel `mt6765-mt6357.c` `.name` / `.driver_name`). Defines `SectionUseCase."HiFi"` pointing to `Dandelion/HiFi.conf` and `BootSequence` enabling the 4 AFE DAPM interconnects (`ADDA_DL_CH1 DL1_CH1`, `ADDA_DL_CH2 DL1_CH2`, `UL1_CH1 ADDA_UL_CH1`, `UL1_CH2 ADDA_UL_CH2`) plus safe idle initial values (`Line Out Source Open`, `Headphone * Open`, `Mic Type Mux ACC`, `PGA L Mux AIN0`, `Lineout Volume 8`, `Mic Volume 3`, switches off).
- `Dandelion/HiFi.conf` — `HiFi` verb with `Speaker`, `Mic`, and optional `Headphones` `SectionDevice` sections.

## Verified PCM and mixer facts

- Card ID on live dandelion is **`xiaomidandelion`** (`/proc/asound/cards`: `0 [xiaomidandelion]: mt6765-mt6357 - xiaomi-dandelion`); card short name is `mt6765-mt6357`. `hw:${CardId},N` expands to e.g. `hw:xiaomidandelion,0`.
- PCM device numbers follow DAI link array order in `mt6765-mt6357.c`:
  - `Playback_1` = **`hw:${CardId},0`** (`pcmC0D0p`), verified **48 kHz, `S16_LE`, 2ch** (`PlaybackChannels 2`).
  - `Capture_1` = **`hw:${CardId},2`** (`pcmC0D2c`, UL1/ADDA_UL), verified **48 kHz, `S16_LE`, 2ch** (`CaptureChannels 2`). `mt6765-afe-pcm.c` allows `channels_min = 1`, so 1ch also opens at the driver level, but **2ch is the live-verified hardware format** (1 kHz speaker-to-mic acoustic loopback measured `p1k_ratio = 0.9922` with `PGA L Mux=AIN0`). The main microphone on `AIN0` feeds the left (`PGA L`) path; clients requesting mono downmix `(L+R)/2` (as Android `AudioRecord` mono does through a HAL, or `alsaucm` + `arecord -c2 --channels=1` / PulseAudio/PipeWire channel map) get a clean mono signal.
  - `Playback_2` (`hw:${CardId},1`, DL2) and `Capture_2` (`hw:${CardId},3`, UL2) exist in the DAI table and are conventionally used for voice-call bridging, not needed for basic speaker/mic HiFi.
- `Lineout Volume` enum/int range is **`0..18`** (`MT6357_AUD_LO_GAIN_MAX = 0x12`; TLV `DECLARE_TLV_DB_SCALE(playback_tlv, -1000, 100, 0)` = `-10 dB` base, `1 dB` per step, so nominal TLV for index `8` is `-2 dB`, index `10` is `0 dB`, index `18` is `+8 dB`). Index **`8`** was live-verified on dandelion's GPIO 153 speaker amp at comfortable loudness.
- `Mic Volume` range is `0..4` (`MT6357_AUDPREAMPLGAIN_MAX = 4`, TLV `0` base + `6 dB`/step = `0..24 dB`); index **`3`** (`18 dB`) was live-verified.
- `Line Out Source` `Playback` is enum **index 2** (`0` is `Open` = disconnected!). `Headphone Left/Right Source` `DAC` is enum **index 2** (exact name has capital `S` in `Source`).

## Installation

### Arch Linux ARM / standard Linux distributions

Copy into the alsa-lib UCM2 directory (typically `/usr/share/alsa/ucm2`):

```sh
install -Dm0644 conf.d/mt6765-mt6357/dandelion.conf /usr/share/alsa/ucm2/conf.d/mt6765-mt6357/dandelion.conf
install -Dm0644 Dandelion/HiFi.conf /usr/share/alsa/ucm2/Dandelion/HiFi.conf
```

### LineageOS (`haretic` / KonstaKANG `lineageos24-dandelion-mainline`)

`haretic`'s Lineage device trees already build alsa-lib with UCM2 and install UCM2 under vendor (e.g. `haretic`'s Rabbit r1 `device/.../audio.mk` installs UCM2 files to `$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/`). Copy both files into whichever UCM2 directory the vendor alsa-lib on your build uses (`/vendor/etc/alsa/ucm2` or `/vendor/etc/ucm2` — check `audio.mk` / `PRODUCT_PACKAGES` for `ucm2` on your device tree, or test with `alsaucm`):

```sh
# On a rooted device (adjust UCM_ROOT to /vendor/etc/alsa/ucm2 or /vendor/etc/ucm2):
UCM_ROOT=/vendor/etc/alsa/ucm2
mkdir -p "$UCM_ROOT/conf.d/mt6765-mt6357" "$UCM_ROOT/Dandelion"
cp dandelion.conf "$UCM_ROOT/conf.d/mt6765-mt6357/dandelion.conf"
cp HiFi.conf      "$UCM_ROOT/Dandelion/HiFi.conf"
```

Then in `device/.../audio.mk` (for `haretic`-style builds), add:

```makefile
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/ucm2/conf.d/mt6765-mt6357/dandelion.conf:$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/conf.d/mt6765-mt6357/dandelion.conf \
    $(LOCAL_PATH)/ucm2/Dandelion/HiFi.conf:$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/Dandelion/HiFi.conf
```

### Testing with `alsaucm`

```sh
# Select the HiFi verb on the card (by card ID or driver short name):
alsaucm -c xiaomidandelion set _verb HiFi

# Switch active device (_swadev disables other devices in the verb and enables this one):
alsaucm -c xiaomidandelion set _verb HiFi set _swadev Speaker
speaker-test -D hw:xiaomidandelion,0 -r 48000 -c 2 -F S16_LE -t sine -f 1000

# Switch to headphones manually:
alsaucm -c xiaomidandelion set _verb HiFi set _swadev Headphones

# Enable mic and record 2s stereo (downmix to mono in client or -c 1):
alsaucm -c xiaomidandelion set _verb HiFi set _enadev Mic
arecord -D hw:xiaomidandelion,2 -r 48000 -c 2 -f S16_LE -d 2 /tmp/mic.wav
```

Note: UCM profiles do not auto-switch speaker ↔ headphones on plug/unplug here because `mt6357.c` exposes no `Jack` kcontrol (`mt6357-accdet` reports `HEADPHONE=1` / `MICROPHONE=1` via **extcon** `/sys/class/extcon/extcon0/state`). Android's Lineage audio HAL (or PulseAudio/PipeWire UCM config with extcon/port switching in userspace) handles jack-based switching.

## Relation to `optional/redroid-stub-hal-audio`

Do **not** install `optional/redroid-stub-hal-audio` on LineageOS or any build that already ships a working Lineage/AOSP audio HAL + UCM2. That legacy HAL is kept **only** as an optional fallback for Redroid/stub-vendor images whose `/vendor/lib/hw/audio.primary.*.so` are tiny non-functional AOSP stubs.
