# Freestanding V4L2 `VIDIOC_QUERYCAP` Probe (`v4l2-querycap`)

Minimal read-only V4L2 capability query tool for AArch64. It performs only `openat(O_RDONLY | O_CLOEXEC)`, `ioctl(VIDIOC_QUERYCAP)`, and `close` — never format, stream, or control calls — and prints one JSON object per device on stdout. Built freestanding with a tiny assembly `_start` (`start_aarch64.S`) and direct Linux AArch64 syscalls (`v4l2_querycap.c`), so it needs **no libc and no dynamic linker** (works on Android bionic, recovery initramfs, or bare Linux).

## Build

Requires `clang` targeting `aarch64-linux-gnu` (with a compatible linker).

```sh
./build.sh
# Optional custom output path:
OUT=/tmp/v4l2-querycap ./build.sh
```

Produces a static `ELF64` `EM_AARCH64` executable named `v4l2-querycap` (`Machine: AArch64`, static, no `INTERP`).

## Usage

```sh
./v4l2-querycap /dev/video0
./v4l2-querycap /dev/video0 /dev/v4l-subdev0 /dev/media0
```

On dandelion, once `camsys` / `mipi-csi` / `seninf` / `camsv` are enabled and probed, typical media nodes are `/dev/video*` (`camsv`), `/dev/v4l-subdev*`, and `/dev/media*`. `v4l2-querycap` is safe to run against any of them.

### Output

Each argument produces exactly one line of JSON on stdout (strings are JSON-escaped and sanitized to printable ASCII):

- Success:
  ```json
  {"path":"/dev/video0","querycap":{"driver":"mtk-camsv","card":"...","bus_info":"...","version":333824,"capabilities":...,"device_caps":...}}
  ```
  Fields: `driver`, `card`, `bus_info`, `version`, `capabilities`, `device_caps` from `struct v4l2_capability` (`VIDIOC_QUERYCAP` = `0x80685600`, 104-byte struct).
- `open` failed (`errno` positive integer):
  ```json
  {"path":"/dev/video0","open_errno":2}
  ```
- `VIDIOC_QUERYCAP` failed (for example on `/dev/media0`, which is a media controller node rather than a V4L2 device node):
  ```json
  {"path":"/dev/media0","querycap_errno":25}
  ```

### Return code (`rc`)

- `rc = 2` with `{"error":"usage: v4l2-querycap DEV [DEV...]"}` when invoked with no device arguments.
- `rc = 0` whenever at least one device argument is given — **per-device failures are reported in the JSON fields `open_errno` / `querycap_errno`**, not via the process exit code. Check the JSON fields when scripting multiple nodes.

Example shell check for a single node:

```sh
out=$(./v4l2-querycap /dev/video0)
rc=$?
echo "rc=$rc $out"
echo "$out" | grep -q '"querycap":' && echo "QUERYCAP_OK" || echo "QUERYCAP_FAILED"
```
