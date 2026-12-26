# GPS NMEA Stream Reader (`gps_nmea_test`)

Freestanding static AArch64 tool that opens `/dev/stpgps` for about 10 seconds, forwards received GNSS NMEA/ASCII bytes to stdout (bounded to the first ~8 KiB), and summarizes byte/read counts. It uses direct Linux AArch64 syscalls with no libc and no dynamic linker.

## Build

```sh
./build.sh
# Optional custom output path:
OUT=/tmp/gps_nmea_test ./build.sh
```

Produces a static `EM_AARCH64` ELF binary `gps_nmea_test`.

## Prerequisites on device

1. Common WMT bring-up (`mtk_btif_drv.ko` then `wmt_drv.ko`, with `WMT_SOC.cfg` and CONSYS patch firmware accessible — see `scripts/connectivity-loader.sh`).
2. `gps_drv.ko` loaded (`insmod gps_drv.ko`). It creates `/dev/stpgps` and `/dev/gps_emi` (`depends: wmt_drv`).
3. Root privileges (or permissions on `/dev/stpgps`).

## Usage

```sh
./gps_nmea_test
```

There are no command-line arguments. The tool:
1. Opens `/dev/stpgps` with `O_RDWR | O_NONBLOCK | O_CLOEXEC`. Opening the device calls `GPS_open` -> `mtk_wcn_wmt_func_on(WMTDRV_TYPE_GPS)`, which powers on the GPS block and drives the external LNA GPIO (GPIO 91, pinctrl `gps_lna_state_*` in DT).
2. Polls and reads for ~10 seconds (`100` iterations of `poll` up to 90 ms each).
3. Prints `GPS_STREAM_SUMMARY` and closes the fd (`GPS_close` calls `mtk_wcn_wmt_func_off(WMTDRV_TYPE_GPS)` to power GPS back off).

Run it from a normal root shell child process — never as PID 1 (`GPS_close` in `stp_chrdev_gps.c` has an explicit early return when `current->pid == 1`, which would skip GPS power-off). If `timeout` is available on device, wrapping with `timeout -s 9 25 ./gps_nmea_test` is good practice.

## Expected output tokens and exit codes

```text
GPS_NMEA_TEST START
GPS_OPEN_OK fd=3
$GPGSV,...
$GPGGA,...

GPS_STREAM_SUMMARY total_bytes=<N> data_reads=<M>
GPS_CLOSE_DONE rc=0
GPS_STREAM_PASS
```

| Token | Meaning | Exit code |
|---|---|---|
| `GPS_OPEN_OK fd=<n>` | `/dev/stpgps` opened (WMT GPS power-on requested). | — |
| `GPS_OPEN_FAIL ret=<errno>` | `open` failed; `ret` is positive errno (e.g. `2` = `ENOENT` when `gps_drv.ko` is not loaded). | `1` |
| `GPS_STREAM_SUMMARY total_bytes=<N> data_reads=<M>` | Total bytes read and number of non-empty reads during the ~10 s window. | — |
| `GPS_CLOSE_DONE rc=<n>` | Result of closing `/dev/stpgps` (`0` on success). | — |
| `GPS_STREAM_PASS` | At least one byte of stream data was received (`total_bytes > 0`). | `0` |
| `GPS_STREAM_EMPTY` | Device opened and closed cleanly, but 0 bytes arrived in the window. | `2` |

## What is verified vs. what depends on sky/daemons

Be clear about the distinction:

- **Verified on hardware (6 GB MT6765 dandelion, 7.3.8)**: loading `gps_drv.ko` and opening/closing `/dev/stpgps` (via `conn_test_helper` `gps-test` — open, ~2 s sleep, close — and the `test` helper) powers GPS and the external LNA on and off cleanly, logging `WMT turn on GPS OK` and `WMT turn off GPS OK` (and `GPS_TEST_PASS` from the helper). Driver load also creates `/dev/stpgps` and `/dev/gps_emi` without needing a separate DT `gps_emi` node.
- **NMEA byte flow is not guaranteed in 10 s**: whether `GPS_STREAM_PASS` (`total_bytes > 0`) is seen within this short window depends on satellite visibility, antenna/LNA signal, cold-start TTFF (time to first fix), and whether NMEA sentences (GGA/RMC/GSV) are being emitted by the GNSS core at that moment. Indoors or with poor sky view you can legitimately see only GSV/GGA fragments or even `total_bytes=0` (`GPS_STREAM_EMPTY`, exit `2`) **even though WMT GPS power-on/off itself works**. `GPS_OPEN_FAIL` (exit `1`) or dmesg WMT errors are driver/power-path failures; `GPS_STREAM_EMPTY` with `GPS_CLOSE_DONE rc=0` is an empty-data result, not proof of a broken power path.
- **Android `LocationManager` location is separate**: turning raw `/dev/stpgps` NMEA into Android location fixes requires MediaTek's proprietary GNSS userspace stack — `mnld` daemon, `libmnl.so`, `/vendor/etc/MNL_Config.xml`, and the matching GNSS HIDL/HAL (`gps.default.so`), which communicate over `/dev/gps_emi` and the STP GPS interface. This tool deliberately exercises only the kernel character device and does not start `mnld`.
