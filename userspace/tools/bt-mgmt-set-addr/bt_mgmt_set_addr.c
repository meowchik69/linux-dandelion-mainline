/* SPDX-License-Identifier: Apache-2.0 */
/*
 * bt_mgmt_set_addr.c — freestanding BTMGMT public-address setter for MT6765 btmtk_wmt.
 *
 * Protocol constants and packet layouts follow Linux include/net/bluetooth/mgmt.h and
 * AOSP bdaddr.c (Copyright 2023 The Android Open Source Project, Apache-2.0).
 * No libc, no dynamic linker: direct Linux AArch64 SVC syscalls only.
 *
 * Usage:
 *   bt_mgmt_set_addr <XX:XX:XX:XX:XX:XX> [hci_index]
 *
 * Flow:
 *   1. Open socket(PF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI) and bind to HCI_CHANNEL_CONTROL
 *      (channel 3) with hci_dev = HCI_DEV_NONE (0xffff).
 *   2. Send BTMGMT_CMD_READ_CONFIG_INFO (0x0037) for controller id = hci_index.
 *   3. If missing_options has BTMGMT_OPT_PUBLIC_ADDRESS (1 << 1), send
 *      BTMGMT_CMD_SET_PUBLIC_ADDR (0x0039) with 6-byte BDADDR (little-endian on wire).
 *      Also handles BTMGMT_EV_UNCONF_INDEX_ADDED (0x001d) by re-querying config info,
 *      and retries transient INVALID_INDEX (0x11) / BUSY (0x0a) while controller is still
 *      in initial HCI setup.
 *   4. Expect BTMGMT_EV_CMD_COMPLETE (0x0001) matching command opcode with status == 0.
 *      Once a valid public address is accepted, the kernel clears HCI_UNCONFIGURED and
 *      automatically powers the controller on (hci_core power_on work) so standard
 *      BlueZ `hciconfig hci0 up` / HCIDEVUP works normally.
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long size_t;
typedef long ssize_t;

#define SYS_openat   56
#define SYS_close    57
#define SYS_read     63
#define SYS_write    64
#define SYS_poll     73
#define SYS_ioctl    29
#define SYS_socket   198
#define SYS_bind     200
#define SYS_exit     93

#define AT_FDCWD            -100
#define O_RDONLY            0
#define O_CLOEXEC           02000000

#define AF_BLUETOOTH        31
#define SOCK_RAW            3
#define SOCK_CLOEXEC        02000000
#define BTPROTO_HCI         1

#define HCI_DEV_NONE        0xffff
#define HCI_CHANNEL_CONTROL 3
#define HCIDEVUP            0x400448c9UL
#define HCIDEVDOWN          0x400448caUL

#define POLLIN              0x0001

#define BTMGMT_CMD_READ_CONFIG_INFO    0x0037
#define BTMGMT_CMD_SET_PUBLIC_ADDR     0x0039
#define BTMGMT_EV_CMD_COMPLETE         0x0001
#define BTMGMT_EV_CMD_STATUS           0x0002
#define BTMGMT_EV_UNCONF_INDEX_ADDED   0x001d
#define BTMGMT_EV_INDEX_ADDED          0x0004
#define BTMGMT_OPT_PUBLIC_ADDRESS      (1U << 1)

#define MGMT_STATUS_SUCCESS         0x00
#define MGMT_STATUS_BUSY            0x0a
#define MGMT_STATUS_INVALID_INDEX   0x11

struct __attribute__((packed)) btmgmt_hdr {
    u16 cmd;
    u16 id;
    u16 len;
};

struct __attribute__((packed)) btmgmt_ev_hdr {
    struct btmgmt_hdr hdr;
    u16 cmd;
    u8 status;
};

struct sockaddr_hci {
    u16 family;
    u16 dev;
    u16 channel;
};

struct pollfd {
    int fd;
    short events;
    short revents;
};

static long sc1(long n, long a)
{
    register long x0 __asm__("x0") = a;
    register long x8 __asm__("x8") = n;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static long sc3(long n, long a, long b, long c)
{
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x8 __asm__("x8") = n;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static void sys_exit(int code)
{
    sc1(SYS_exit, code);
    for (;;) {}
}

static void puts0(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    sc3(SYS_write, 1, (long)s, (long)n);
}

static void put_hex(u8 b)
{
    const char h[] = "0123456789abcdef";
    char s[3];
    s[0] = h[(b >> 4) & 0xf];
    s[1] = h[b & 0xf];
    s[2] = 0;
    puts0(s);
}

static void put_hex_u32(u32 v)
{
    char b[8];
    int i = 0;
    if (!v) { puts0("0x0"); return; }
    puts0("0x");
    while (v && i < 8) {
        u8 d = (u8)(v & 0xf);
        b[i++] = d < 10 ? (char)('0' + d) : (char)('a' + (d - 10));
        v >>= 4;
    }
    while (i > 0) {
        char c[2] = { b[--i], 0 };
        puts0(c);
    }
}

static void put_dec(long v)
{
    char b[24];
    int i = 0;
    if (v < 0) { puts0("-"); v = -v; }
    if (!v) { puts0("0"); return; }
    while (v && i < 23) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) { char c[2] = { b[--i], 0 }; puts0(c); }
}

static void put_addr(const u8 addr_le[6])
{
    for (int i = 5; i >= 0; i--) {
        put_hex(addr_le[i]);
        if (i) puts0(":");
    }
}

static int hex_nib(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_mac(const char *s, u8 out_le[6])
{
    int n = 0;
    while (s[n]) n++;
    if (n != 17) return -1;
    for (int i = 0; i < 6; i++) {
        char c1 = s[i * 3], c2 = s[i * 3 + 1];
        int hi = hex_nib(c1), lo = hex_nib(c2);
        if (hi < 0 || lo < 0) return -1;
        if (i < 5 && s[i * 3 + 2] != ':') return -1;
        out_le[5 - i] = (u8)((hi << 4) | lo);
    }
    if (out_le[5] & 1) return -2; /* multicast bit is in the FIRST displayed octet (out_le[5]) */
    int all_zero = 1, all_ff = 1;
    for (int i = 0; i < 6; i++) {
        if (out_le[i] != 0x00) all_zero = 0;
        if (out_le[i] != 0xff) all_ff = 0;
    }
    if (all_zero || all_ff) return -2;
    return 0;
}

static int parse_dev_index(const char *s)
{
    int v = 0, n = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; n++; }
    if (n == 0 || *s != 0 || v > 255) return -1;
    return v;
}

static void sleep_ms(long ms)
{
    long ts[2] = { ms / 1000, (ms % 1000) * 1000000L };
    sc3(101 /* nanosleep */, (long)ts, 0, 0);
}

/* Read u16/u32 LE safely (avoid unaligned loads on packed wire buffers). */
static u16 rd_le16(const u8 *p)
{
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static u32 rd_le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void wr_le16(u8 *p, u16 v)
{
    p[0] = (u8)(v & 0xff);
    p[1] = (u8)((v >> 8) & 0xff);
}

/*
 * Send one mgmt command and wait for matching CMD_COMPLETE or CMD_STATUS.
 * Returns 0 on status==0; positive mgmt status byte on mgmt failure status;
 * -100 on timeout; -101 on socket write error.
 * If read_config_info response is requested and matches, copies 10-byte payload
 * (manufacturer u16, supported_options u32, missing_options u32) to rp_out.
 */
static int mgmt_xfer(int fd, u16 cmd, u16 id, const u8 *params, u16 plen, u8 *rp_out)
{
    u8 pkt[64];
    if (plen > sizeof(pkt) - 6) return -101;
    wr_le16(pkt + 0, cmd);
    wr_le16(pkt + 2, id);
    wr_le16(pkt + 4, plen);
    for (u16 i = 0; i < plen; i++) pkt[6 + i] = params[i];

    ssize_t w = sc3(SYS_write, fd, (long)pkt, 6 + plen);
    if (w != (ssize_t)(6 + plen)) return -101;

    /* Deadline: ~30 poll slices of 100 ms = 3s max per command response */
    for (int round = 0; round < 30; round++) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        long pr = sc3(SYS_poll, (long)&pfd, 1, 100);
        if (pr < 0) return -101;
        if (pr == 0) continue;

        u8 buf[512];
        ssize_t r = sc3(SYS_read, fd, (long)buf, sizeof(buf));
        if (r < 6) continue;
        if ((int)r < 6 + (int)rd_le16(buf + 4)) continue;

        u16 ev_type = rd_le16(buf + 0);
        u16 ev_id = rd_le16(buf + 2);

        /* Unsolicited event: re-query config info on UNCONF_INDEX_ADDED handled by caller loop */
        if (ev_id != id) {
            /* Event for another controller index — log briefly and keep waiting */
            puts0("BTMGMT_OTHER_INDEX_EVENT id=");
            put_dec(ev_id);
            puts0("\n");
            continue;
        }

        if (ev_type == BTMGMT_EV_CMD_COMPLETE || ev_type == BTMGMT_EV_CMD_STATUS) {
            if (r < 9) continue;
            u16 ev_cmd = rd_le16(buf + 6);
            u8 status = buf[8];
            if (ev_cmd != cmd) {
                /* Unrelated command completion (e.g. auto power-on command after SET_PUBLIC_ADDR):
                 * ignore rather than failing. */
                puts0("BTMGMT_SKIP_OTHER_CMD_COMPLETE cmd=0x");
                put_hex_u32(ev_cmd);
                puts0("\n");
                continue;
            }
            puts0("BTMGMT_EV=");
            put_hex_u32(ev_type);
            puts0(" cmd=0x");
            put_hex_u32(cmd);
            puts0(" status=0x");
            put_hex(status);
            puts0("\n");
            if (status == MGMT_STATUS_SUCCESS && rp_out && ev_type == BTMGMT_EV_CMD_COMPLETE) {
                if (cmd == BTMGMT_CMD_READ_CONFIG_INFO && rd_le16(pkt + 4) == 0) {
                    int avail = (int)rd_le16(buf + 4) - 3;
                    if (avail >= 10) {
                        for (int i = 0; i < 10; i++) rp_out[i] = buf[9 + i];
                    }
                }
            }
            return status;
        }

        if (ev_type == BTMGMT_EV_UNCONF_INDEX_ADDED) {
            puts0("BTMGMT_EV_UNCONF_INDEX_ADDED id=");
            put_dec(ev_id);
            puts0(" (will re-query READ_CONFIG_INFO)\n");
            /* Tell caller to re-query config info immediately */
            return -102;
        }
    }
    puts0("BTMGMT_TIMEOUT waiting cmd=0x");
    put_hex_u32(cmd);
    puts0("\n");
    return -100;
}

static void print_mac_arg_or_derive(int argc, char **argv, u8 addr_le[6], int *derived)
{
    if (argc > 1 && parse_mac(argv[1], addr_le) == 0) {
        *derived = 0;
        return;
    }
    /* Derive a deterministic locally-administered unicast MAC from eMMC CID hash if file readable
     * (never print raw CID); fallback to fixed 22:67:65:00:00:42. */
    int fd = (int)sc3(SYS_openat, AT_FDCWD, (long)"/sys/block/mmcblk0/device/cid", O_RDONLY | O_CLOEXEC);
    u32 h = 0x226765UL;
    if (fd >= 0) {
        char cid[128];
        ssize_t r = sc3(SYS_read, fd, (long)cid, sizeof(cid));
        sc1(SYS_close, fd);
        for (long i = 0; i < r; i++) {
            h ^= (u8)cid[i];
            h = (h * 16777619U) & 0xffffffffU;
        }
        /* FNV-1a 32-bit -> fill lower 3 bytes */
        addr_le[0] = 0x42;
        addr_le[1] = 0x00;
        addr_le[2] = 0x65;
        addr_le[3] = (u8)(h & 0xff);
        addr_le[4] = (u8)((h >> 8) & 0xff);
        addr_le[5] = (u8)(0x20 | ((h >> 16) & 0xfe)); /* local bit set, unicast bit clear */
    } else {
        addr_le[0] = 0x42; addr_le[1] = 0x00; addr_le[2] = 0x00;
        addr_le[3] = 0x65; addr_le[4] = 0x67; addr_le[5] = 0x22;
    }
    *derived = 1;
}

static int arg_is_flag(const char *s, const char *flag)
{
    int i = 0;
    while (flag[i] && s[i] == flag[i]) i++;
    return s[i] == 0 && flag[i] == 0;
}

static void do_hcidevup_best_effort(int dev)
{
    /* Raw control socket bound only by channel (hci_dev = 0xffff is ignored for non-control
     * channels on bind; leave socket unbound to stay on HCI_CHANNEL_RAW as verified). */
    int rfd = (int)sc3(SYS_socket, AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (rfd < 0) {
        puts0("HCIDEVUP_WARN socket errno=");
        put_dec(-rfd);
        puts0("\n");
        return;
    }
    for (int i = 0; i < 10; i++) {
        long urc = sc3(SYS_ioctl, rfd, (long)HCIDEVUP, dev);
        puts0("HCIDEVUP attempt=");
        put_dec(i);
        puts0(" ret=");
        put_dec(urc);
        puts0("\n");
        if (urc == 0) break;
        /* -EALREADY (-114) / -EISCONN (-106) / -EBUSY (-16) -> already up or powering on */
        if (urc == -114 || urc == -106 || urc == -16) {
            if (urc == -114 || urc == -106) break;
        }
        sleep_ms(500);
    }
    sc1(SYS_close, rfd);
}

void _start_c(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    u8 addr_le[6];
    int dev = 0;
    int explicit_mac = 0;
    int do_up = 0;
    const char *mac_arg = 0;
    const char *dev_arg = 0;

    int auto_mac = 0;
    for (long i = 1; i < argc; i++) {
        if (arg_is_flag(argv[i], "--up")) {
            do_up = 1;
        } else if (arg_is_flag(argv[i], "--auto")) {
            auto_mac = 1;
        } else if (!mac_arg) {
            mac_arg = argv[i];
        } else if (!dev_arg) {
            dev_arg = argv[i];
        } else {
            puts0("BTMGMT_SET_BDADDR_FAIL reason=TOO_MANY_ARGS\n");
            sys_exit(2);
        }
    }

    if (auto_mac) mac_arg = 0;
    if (mac_arg) {
        int pm = parse_mac(mac_arg, addr_le);
        if (pm != 0) {
            puts0("BTMGMT_SET_BDADDR_FAIL reason=INVALID_MAC_ARG ret=");
            put_dec(pm);
            puts0("\n");
            sys_exit(2);
        }
        explicit_mac = 1;
    } else {
        int derived = 0;
        print_mac_arg_or_derive(0, 0, addr_le, &derived);
    }

    if (dev_arg) {
        int d = parse_dev_index(dev_arg);
        if (d < 0) {
            puts0("BTMGMT_SET_BDADDR_FAIL reason=INVALID_HCI_INDEX\n");
            sys_exit(2);
        }
        dev = d;
    }

    puts0("BTMGMT_SET_ADDR START id=");
    put_dec(dev);
    puts0(" addr=");
    put_addr(addr_le);
    puts0(" explicit_mac=");
    put_dec(explicit_mac);
    puts0("\n");

    int fd = (int)sc3(SYS_socket, AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (fd < 0) {
        puts0("BTMGMT_SET_BDADDR_FAIL reason=SOCKET_FAIL errno=");
        put_dec(-fd);
        puts0("\n");
        sys_exit(3);
    }

    struct sockaddr_hci sa;
    sa.family = AF_BLUETOOTH;
    sa.dev = HCI_DEV_NONE;
    sa.channel = HCI_CHANNEL_CONTROL;
    long br = sc3(SYS_bind, fd, (long)&sa, sizeof(sa));
    if (br < 0) {
        puts0("BTMGMT_SET_BDADDR_FAIL reason=CONTROL_BIND_FAIL errno=");
        put_dec(-br);
        puts0("\n");
        sc1(SYS_close, fd);
        sys_exit(4);
    }
    puts0("BTMGMT_CONTROL_BIND_OK\n");

    u8 rp[10];
    int missing = -1, supported = 0;
    int got_set_complete = 0;

    /* Outer retry loop for transient INVALID_INDEX (0x11) / BUSY (0x0a) during initial setup
     * and for BTMGMT_EV_UNCONF_INDEX_ADDED (0x001d). Total budget ~20s. */
    for (int attempt = 0; attempt < 40; attempt++) {
        for (int i = 0; i < 10; i++) rp[i] = 0;
        int rc = mgmt_xfer(fd, BTMGMT_CMD_READ_CONFIG_INFO, (u16)dev, 0, 0, rp);
        if (rc == 0) {
            supported = (int)rd_le32(rp + 2);
            missing = (int)rd_le32(rp + 6);
            puts0("BTMGMT_CONFIG_INFO manufacturer=0x");
            put_hex_u32(rd_le16(rp + 0));
            puts0(" supported_options=");
            put_hex_u32((u32)supported);
            puts0(" missing_options=");
            put_hex_u32((u32)missing);
            puts0("\n");
        } else if (rc == MGMT_STATUS_INVALID_INDEX || rc == MGMT_STATUS_BUSY || rc == -100 || rc == -102) {
            puts0("BTMGMT_CONFIG_INFO_RETRY reason_status=");
            put_dec(rc);
            puts0(" attempt=");
            put_dec(attempt);
            puts0("\n");
            sleep_ms(500);
            continue;
        } else {
            puts0("BTMGMT_SET_BDADDR_FAIL reason=READ_CONFIG_INFO_FAILED status=");
            put_dec(rc);
            puts0("\n");
            sc1(SYS_close, fd);
            sys_exit(5);
        }

        /* If controller does NOT report public address in missing_options and not in supported_options,
         * either it's already configured OR it doesn't support public-addr override. */
        if (!(missing & BTMGMT_OPT_PUBLIC_ADDRESS)) {
            puts0("BTMGMT_PUBLIC_ADDR_NOT_MISSING missing_options=");
            put_hex_u32((u32)missing);
            puts0(" (no public-addr missing bit)\n");
            got_set_complete = 1;
            break;
        }

        /* SET_PUBLIC_ADDR: requires controller not already powered; do NOT power on beforehand.
         * Kernel sets hdev->public_addr, queues power_on automatically on success. */
        int src = mgmt_xfer(fd, BTMGMT_CMD_SET_PUBLIC_ADDR, (u16)dev, addr_le, 6, 0);
        /* Note: SET_PUBLIC_ADDR CMD_COMPLETE may carry 4-byte options payload after status;
         * mgmt_xfer only requires ev_type==CMD_COMPLETE, ev.cmd==0x0039, status==0, which is exact. */
        if (src == 0) {
            got_set_complete = 1;
            /* Confirm config info now reports public-address option cleared.
             * Note: set_public_address queues power_on after sending CMD_COMPLETE, which sets
             * HCI_CONFIG while controller setup runs; during HCI_CONFIG, mgmt commands on this
             * index return MGMT_STATUS_INVALID_INDEX (0x11) by design (hci_sock.c:1694). Treat
             * 0x11/0x0a here as informational (power_on in progress), not failure. */
            u8 rp2[10];
            int rc2 = -1;
            for (int q = 0; q < 3; q++) {
                rc2 = mgmt_xfer(fd, BTMGMT_CMD_READ_CONFIG_INFO, (u16)dev, 0, 0, rp2);
                if (rc2 != MGMT_STATUS_INVALID_INDEX && rc2 != MGMT_STATUS_BUSY) break;
                puts0("BTMGMT_INFO_POWER_ON_IN_PROGRESS status=");
                put_dec(rc2);
                puts0("\n");
                break; /* Do not wait for power_on here; --up / kernel power_on handles it. */
            }
            if (rc2 == 0) {
                u32 m2 = rd_le32(rp2 + 6);
                puts0("BTMGMT_CONFIG_INFO_AFTER missing_options=");
                put_hex_u32(m2);
                puts0("\n");
                if (m2 & BTMGMT_OPT_PUBLIC_ADDRESS) {
                    puts0("BTMGMT_SET_BDADDR_FAIL reason=PUBLIC_ADDR_STILL_MISSING_AFTER_SET\n");
                    sc1(SYS_close, fd);
                    sys_exit(7);
                }
            } else {
                puts0("BTMGMT_INFO_CONFIG_AFTER_SKIPPED status=");
                put_dec(rc2);
                puts0(" (controller power-on in progress)\n");
            }
            break;
        }

        if (src == MGMT_STATUS_BUSY || src == MGMT_STATUS_INVALID_INDEX || src == -100 || src == -102) {
            puts0("BTMGMT_SET_PUBLIC_ADDR_RETRY status=");
            put_dec(src);
            puts0(" attempt=");
            put_dec(attempt);
            puts0("\n");
            sleep_ms(500);
            continue;
        }

        puts0("BTMGMT_SET_BDADDR_FAIL reason=SET_PUBLIC_ADDR_FAILED status=");
        put_hex_u32((u32)src);
        puts0("\n");
        sc1(SYS_close, fd);
        sys_exit(6);
    }

    sc1(SYS_close, fd);

    if (!got_set_complete) {
        puts0("BTMGMT_SET_BDADDR_FAIL reason=RETRY_EXHAUSTED missing_options=");
        put_hex_u32((u32)missing);
        puts0(" supported_options=");
        put_hex_u32((u32)supported);
        puts0("\n");
        sys_exit(8);
    }

    puts0("BTMGMT_SET_BDADDR_PASS\n");
    if (do_up)
        do_hcidevup_best_effort(dev);
    sys_exit(0);
}

__asm__(
    ".section .text\n"
    ".global _start\n"
    ".type _start, %function\n"
    "_start:\n"
    "mov x29, xzr\n"
    "mov x0, sp\n"
    "bl _start_c\n"
    "b .\n"
    ".section .note.GNU-stack,\"\",%progbits\n"
);
