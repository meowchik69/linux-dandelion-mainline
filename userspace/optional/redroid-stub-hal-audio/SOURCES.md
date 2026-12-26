# Third-Party Source and AOSP Header Provenance

- Upstream tag for all AOSP-derived files: `refs/tags/android-13.0.0_r18` (Android 13.0.0 r18).
- Retrieval method: `https://android.googlesource.com/platform/<repo>/+/{tag}/{path}?format=TEXT` (base64-decoded). Every file listed below is **unmodified upstream content**, verified byte-for-byte by sha256.
- In this directory, tinyalsa lives under `tinyalsa/` (upstream `external/tinyalsa/` paths are mapped to `tinyalsa/`; upstream `tinyalsa/Android.bp` is omitted because the top-level `Android.bp` in this directory builds the HAL and tinyalsa sources together).
- HAL code (`audio_hw.c`) is written specifically for Redmi 9A (`dandelion`). tinyalsa is compiled statically into `audio.primary.*.so` with `-fvisibility=hidden` (no runtime dependency on system `libtinyalsa.so`, no exported `pcm_*`/`mixer_*` dynamic symbols). Upstream tinyalsa compiler warnings are silenced with `-Wno-*` flags; `audio_hw.c` itself is compiled with `-Wall -Wextra -Werror` (`-Wno-unused-parameter`).
- tinyalsa license: BSD 3-Clause (see `tinyalsa/NOTICE`, copyright The Android Open Source Project). AOSP `libhardware` / `libsystem` / `system/media` headers are Apache-2.0 licensed (see upstream repo LICENSE files and per-file SPDX headers).

## external/tinyalsa (14 files)

Upstream root: `https://android.googlesource.com/platform/external/tinyalsa/+/refs/tags/android-13.0.0_r18/`

| Local path | Upstream path | Size (B) | SHA-256 |
|---|---|---:|---|
| `tinyalsa/NOTICE` | `NOTICE` | 1515 | `ea22a4711f5250f88a4d7011fbc65367d1b02ac954dcc49f5b6d7c135e6537c4` |
| `tinyalsa/include/tinyalsa/asoundlib.h` | `include/tinyalsa/asoundlib.h` | 12629 | `0dbaf0fa0f6270c8260b622c636b839bd4ec3f1276a4d0ec49918dcb6b9c58ff` |
| `tinyalsa/include/tinyalsa/mixer_plugin.h` | `include/tinyalsa/mixer_plugin.h` | 8397 | `1d29c103bb738a9646ba5038a213dfa4b27659fc8e44144c8a27ffc107ef21d9` |
| `tinyalsa/include/tinyalsa/pcm_plugin.h` | `include/tinyalsa/pcm_plugin.h` | 4055 | `f5d9659f72c87f1b49f538845e0cb2950cd2d28fbff031029ec338dbd2d61078` |
| `tinyalsa/mixer.c` | `mixer.c` | 25679 | `0c91ff18cd6ea772c6f01abb6c8ef2a64e94c1982331b2c919878fcc228c5e30` |
| `tinyalsa/mixer_hw.c` | `mixer_hw.c` | 3335 | `5fe96311043a2d12466142b32ba56962a21abf26d87297f89825b61fb6cf9191` |
| `tinyalsa/mixer_io.h` | `mixer_io.h` | 2199 | `015c79ce04c596e069ce473666d819e29bfea0454747aba0583f72faadeaf3df` |
| `tinyalsa/mixer_plugin.c` | `mixer_plugin.c` | 14008 | `536d0eb6d0b48c4efa13df9d1ecbb071c35b4d6888599922f1575ad2fe51644e` |
| `tinyalsa/pcm.c` | `pcm.c` | 39789 | `d7e36c3ddec119e1a6d6f2481476a37ae325cbc9b89af0fb6f35d7f556efbdcf` |
| `tinyalsa/pcm_hw.c` | `pcm_hw.c` | 4090 | `c553af08c4d25c79103c76587b5814c7df9f08be2095815bd2d4839da2e4ace0` |
| `tinyalsa/pcm_io.h` | `pcm_io.h` | 2144 | `767e08ddda8912aeed0a66488b2f76064e9fa5a2364215926132349d384d7779` |
| `tinyalsa/pcm_plugin.c` | `pcm_plugin.c` | 22648 | `441697dd2ef6d46636ea37fb2d7e912b08eb2d9dfeb05bdc58ede0bb49709c08` |
| `tinyalsa/snd_utils.c` | `snd_utils.c` | 4265 | `15952c4564e4d7720a9ccf8f11862fe9de44cd1ffff547a7687be57c657eafb8` |
| `tinyalsa/snd_utils.h` | `snd_utils.h` | 2602 | `28c4ae53428d4860b8342f8b7216dba17a638de5ba4c21ec19852d4a6784c493` |

## hardware/libhardware (3 files)

Upstream root: `https://android.googlesource.com/platform/hardware/libhardware/+/refs/tags/android-13.0.0_r18/include/`

| Local path | Upstream path | Size (B) | SHA-256 |
|---|---|---:|---|
| `aosp-include/hardware/audio.h` | `hardware/audio.h` | 45206 | `8f9245d34b8c441e590342cd57f012b6a45eab2e0b2aa18488a14f03d9003ba9` |
| `aosp-include/hardware/audio_effect.h` | `hardware/audio_effect.h` | 16994 | `35465295c44521ee7e548bb73c4980d0641d670651328f2002b56b5f5f5d1e81` |
| `aosp-include/hardware/hardware.h` | `hardware/hardware.h` | 8063 | `05cc2f0108d6c87e36384380559943d34acd104e3c2ade9aeba4415cfb23aee8` |

## system/core (`libsystem` / `libcutils` includes, 8 files)

Upstream root: `https://android.googlesource.com/platform/system/core/+/refs/tags/android-13.0.0_r18/`

| Local path | Upstream path | Size (B) | SHA-256 |
|---|---|---:|---|
| `aosp-include/cutils/bitops.h` | `libcutils/include/cutils/bitops.h` | 1078 | `98cc23dc740cf827c27804f3f221abe7842c5c157cbb5f7a579294fe0c1b9dcd` |
| `aosp-include/cutils/native_handle.h` | `libcutils/include/cutils/native_handle.h` | 3112 | `274d7252085f24c975191eb07f209166a78aa1d92d6a7a1f32a84b9b6ae4a42d` |
| `aosp-include/system/graphics-base-v1.0.h` | `libsystem/include/system/graphics-base-v1.0.h` | 6868 | `1950723d8660b2c00cf5685f51031e79af0814ad4c00b94ef48caf4af3646d1f` |
| `aosp-include/system/graphics-base-v1.1.h` | `libsystem/include/system/graphics-base-v1.1.h` | 1644 | `8e22bfdc66a7ec548e972238b53e827574303ea3c066a7cd4e9708159b5b6d39` |
| `aosp-include/system/graphics-base-v1.2.h` | `libsystem/include/system/graphics-base-v1.2.h` | 948 | `1c22b50c060d6e9709b1e68ffc0d4a5d309166d640620f3f21ddc12d62a5c226` |
| `aosp-include/system/graphics-base.h` | `libsystem/include/system/graphics-base.h` | 212 | `58dadf516c74c48ebf0ca652f5eb5fb15a0f432fe7b4d18888bf36b42444fa4a` |
| `aosp-include/system/graphics-sw.h` | `libsystem/include/system/graphics-sw.h` | 574 | `957e089937f69aee425c4a2de7995ab42bfbee606567963af625fa429e7f5497` |
| `aosp-include/system/graphics.h` | `libsystem/include/system/graphics.h` | 9158 | `3ad78e6b394e080fb034e1ae4ff6f893e2ecf6c093235990b3d9e8d0daf8250d` |

## system/media (9 files)

Upstream root: `https://android.googlesource.com/platform/system/media/+/refs/tags/android-13.0.0_r18/audio/include/`

| Local path | Upstream path | Size (B) | SHA-256 |
|---|---|---:|---|
| `aosp-include/system/audio-base-utils.h` | `system/audio-base-utils.h` | 23849 | `de24fd8d162d45131ce4f670774adacddc22b7e158a2b271f32db49ac1b36be3` |
| `aosp-include/system/audio-base-v7.0.h` | `system/audio-base-v7.0.h` | 1839 | `8297dd0b2a524a2dae2a1f2d67db06f47913f68673155e30370afe5cca57fc3c` |
| `aosp-include/system/audio-base-v7.1.h` | `system/audio-base-v7.1.h` | 545 | `358504369aa00b6c1370707cffc1b3d79f6877289cbcc47edf4c7aec8dfcff0e` |
| `aosp-include/system/audio-base.h` | `system/audio-base.h` | 858 | `76a628d0a1cf548a698b057c6a00334b727295bfef1cac10dfd4fecf80bd2a0a` |
| `aosp-include/system/audio-hal-enums.h` | `system/audio-hal-enums.h` | 40074 | `bd27524fe7e4c6d4c7065e21f652878126f949bed5a6214e6f533915640d5578` |
| `aosp-include/system/audio.h` | `system/audio.h` | 92699 | `833d32760b7537f5fb8112419a66d4295cf83a33a865f7deb8ba3ad79e56d5fa` |
| `aosp-include/system/audio_common-base.h` | `system/audio_common-base.h` | 1203 | `42cf7549b19fe820aeea1428403910a8e0e586bc542c3e3c5b756f98a9288aab` |
| `aosp-include/system/audio_effect-base.h` | `system/audio_effect-base.h` | 4871 | `0dc8d6260e9cad4e2b26a06806a5b38732ad45bcf5963aa7d80359ea9dd9702e` |
| `aosp-include/system/audio_effect.h` | `system/audio_effect.h` | 28466 | `4279ef33d0d0cc29f38c78ef4bc41affd1d0937f6f7d2de56ddc367c549fae01` |
