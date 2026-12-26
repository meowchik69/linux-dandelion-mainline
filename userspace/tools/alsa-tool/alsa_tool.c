/*
 * Minimal freestanding ALSA control & PCM test tool for dandelion (arm64).
 * No libc, no dynamic linker, direct Linux UAPI ioctls and syscalls.
 *
 * Build:
 *   clang --target=aarch64-linux-gnu -nostdlib -static -fno-stack-protector \
 *         -ffreestanding -fno-builtin -O2 -Wall -Wextra alsa_tool.c -o bin/alsa_tool
 */

typedef unsigned char u8;
#ifdef ALSA_MOCK_TEST
#include <string.h>
#endif
typedef unsigned short u16;
typedef unsigned int u32;
typedef int i32;
typedef unsigned long u64;
typedef long i64;
typedef unsigned long size_t;
typedef long ssize_t;

#define NULL ((void *)0)

#ifndef __cplusplus
_Static_assert(sizeof(long) == 8, "requires 64-bit ABI");
#endif

/* ---------------- Linux syscall numbers (aarch64 target; x86_64 only for local self-test) ---------------- */
#ifdef __aarch64__
#define SYS_IOCTL      29
#define SYS_OPENAT     56
#define SYS_CLOSE      57
#define SYS_LSEEK      62
#define SYS_READ       63
#define SYS_WRITE      64
#define SYS_PPOLL      73
#define SYS_EXIT_GROUP 94
#define SYS_NANOSLEEP  101
#define SYS_MMAP       222
#elif defined(__x86_64__)
#define SYS_IOCTL      16
#define SYS_OPENAT     257
#define SYS_CLOSE      3
#define SYS_LSEEK      8
#define SYS_READ       0
#define SYS_WRITE      1
#define SYS_PPOLL      271
#define SYS_EXIT_GROUP 231
#define SYS_NANOSLEEP  35
#define SYS_MMAP       9
#endif

#define AT_FDCWD       (-100)
#define O_RDONLY       0
#define O_WRONLY       1
#define O_RDWR         2
#define O_CREAT        0x40
#define O_TRUNC        0x200
#define O_NONBLOCK     0x800
#define O_CLOEXEC      0x80000

#define PROT_READ      1
#define PROT_WRITE     2
#define MAP_PRIVATE    2
#define MAP_ANONYMOUS  0x20

static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
#ifdef __aarch64__
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return x0;
#elif defined(__x86_64__)
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    long ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
#else
    (void)n;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;
    return -38;
#endif
}

#ifdef ALSA_MOCK_TEST
int mock_open(const char *path, int flags, int mode);
long mock_read(int fd, void *buf, long n);
long mock_write(int fd, const void *buf, long n);
int mock_close(int fd);
long mock_lseek(int fd, long off, int whence);
long mock_ioctl(int fd, unsigned long req, void *arg);
void *mock_mmap(void *addr, long len, int prot, int flags, int fd, long off);
void mock_sleep_ms(long ms);
int mock_poll_wait(int fd, short events, int timeout_ms);
#define sys_open mock_open
#define sys_read mock_read
#define sys_write mock_write
#define sys_close mock_close
#define sys_lseek mock_lseek
#define sys_ioctl mock_ioctl
#define sys_mmap mock_mmap
#define sleep_ms mock_sleep_ms
#define poll_wait mock_poll_wait
#else

static int sys_open(const char *path, int flags, int mode)
{
    return (int)sys6(SYS_OPENAT, AT_FDCWD, (long)path, flags, mode, 0, 0);
}
static long sys_read(int fd, void *buf, long n)
{
    return sys6(SYS_READ, fd, (long)buf, n, 0, 0, 0);
}
static long sys_write(int fd, const void *buf, long n)
{
    return sys6(SYS_WRITE, fd, (long)buf, n, 0, 0, 0);
}
static int sys_close(int fd)
{
    return (int)sys6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
}
static long sys_lseek(int fd, long off, int whence)
{
    return sys6(SYS_LSEEK, fd, off, whence, 0, 0, 0);
}
static long sys_ioctl(int fd, unsigned long req, void *arg)
{
    return sys6(SYS_IOCTL, fd, (long)req, (long)arg, 0, 0, 0);
}
static void *sys_mmap(void *addr, long len, int prot, int flags, int fd, long off)
{
    return (void *)sys6(SYS_MMAP, (long)addr, len, prot, flags, fd, off);
}
static void sleep_ms(long ms)
{
    struct { long tv_sec; long tv_nsec; } ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    sys6(SYS_NANOSLEEP, (long)&ts, 0, 0, 0, 0, 0);
}
struct pollfd { int fd; short events; short revents; };
static int poll_wait(int fd, short events, int timeout_ms)
{
    struct pollfd p;
    struct { long tv_sec; long tv_nsec; } ts;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    ts.tv_sec = timeout_ms / 1000;
    ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
    return (int)sys6(SYS_PPOLL, (long)&p, 1, (long)&ts, 0, 8, 0);
}
#endif

/* ---------------- memory/string helpers (global for compiler) ---------------- */
#ifndef ALSA_MOCK_TEST
void *memset(void *dst, int c, size_t n)
{
    u8 *d = (u8 *)dst;
    for (size_t i = 0; i < n; i++) d[i] = (u8)c;
    return dst;
}
void *memcpy(void *dst, const void *src, size_t n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const u8 *pa = (const u8 *)a, *pb = (const u8 *)b;
    for (size_t i = 0; i < n; i++)
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    return 0;
}
#endif
static size_t xstrlen(const char *s)
{
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}
static int xstrcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(u8)*a - (int)(u8)*b;
}
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int xstrcasecmp(const char *a, const char *b)
{
    while (*a && lower((u8)*a) == lower((u8)*b)) { a++; b++; }
    return lower((u8)*a) - lower((u8)*b);
}

/* ---------------- tiny stdout/stderr formatting ---------------- */
static void outs_fd(int fd, const char *s) { sys_write(fd, s, (long)xstrlen(s)); }
static void outs(const char *s) { outs_fd(1, s); }
static void errs(const char *s) { outs_fd(2, s); }
static void out_u32(unsigned int v);
static void out_i64(long v);
static void out_u64_dec(unsigned long u);

static const short SINE_Q[65] = {
    0,804,1608,2410,3212,4011,4808,5602,6393,7179,7962,8739,9512,10278,11039,11793,
    12539,13279,14010,14732,15446,16151,16846,17530,18204,18868,19519,20159,20787,
    21403,22005,22594,23170,23731,24279,24811,25329,25832,26319,26790,27245,27683,
    28105,28510,28898,29268,29621,29956,30273,30571,30852,31113,31356,31580,31785,
    31971,32137,32285,32412,32521,32609,32678,32728,32757,32767
};

static void out_u32(unsigned int v)
{
    char b[16];
    int i = 0;
    if (!v) { outs("0"); return; }
    while (v) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i) { char c = b[--i]; sys_write(1, &c, 1); }
}
static void out_i64(long v)
{
    char b[24];
    int i = 0;
    unsigned long u;
    if (v < 0) { outs("-"); u = (unsigned long)(-(v + 1)) + 1; }
    else u = (unsigned long)v;
    if (!u) { outs("0"); return; }
    while (u) { b[i++] = (char)('0' + (u % 10)); u /= 10; }
    while (i) { char c = b[--i]; sys_write(1, &c, 1); }
}
static void out_int_pair(long a, long b)
{
    out_i64(a);
    outs(",");
    out_i64(b);
}
static void fail_errno(const char *what, long ret)
{
    errs("ERROR: ");
    errs(what);
    errs(" failed, errno=");
    {
        char b[16]; int i = 0; long v = -ret;
        if (!v) { errs("0"); }
        else {
            while (v) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
            while (i) { char c = b[--i]; sys_write(2, &c, 1); }
        }
    }
    errs("\n");
}

/* ---------------- ALSA UAPI definitions (7.3.8 include/uapi/sound/asound.h) ---------------- */
#define _IOC_NRBITS 8
#define _IOC_TYPEBITS 8
#define _IOC_SIZEBITS 14
#define _IOC_DIRBITS 2
#define _IOC_NRSHIFT 0
#define _IOC_TYPESHIFT (_IOC_NRSHIFT + _IOC_NRBITS)
#define _IOC_SIZESHIFT (_IOC_TYPESHIFT + _IOC_TYPEBITS)
#define _IOC_DIRSHIFT (_IOC_SIZESHIFT + _IOC_SIZEBITS)
#define _IOC_NONE 0
#define _IOC_WRITE 1
#define _IOC_READ 2
#define _IOC(dir, type, nr, size) (((dir) << _IOC_DIRSHIFT) | ((type) << _IOC_TYPESHIFT) | ((nr) << _IOC_NRSHIFT) | ((size) << _IOC_SIZESHIFT))
#define _IO(type, nr) _IOC(_IOC_NONE, (type), (nr), 0)
#define _IOR(type, nr, t) _IOC(_IOC_READ, (type), (nr), sizeof(t))
#define _IOW(type, nr, t) _IOC(_IOC_WRITE, (type), (nr), sizeof(t))
#define _IOWR(type, nr, t) _IOC(_IOC_READ | _IOC_WRITE, (type), (nr), sizeof(t))

struct snd_ctl_elem_id {
    unsigned int numid;
    unsigned int iface;
    unsigned int device;
    unsigned int subdevice;
    unsigned char name[44];
    unsigned int index;
};
struct snd_ctl_elem_list {
    unsigned int offset;
    unsigned int space;
    unsigned int used;
    unsigned int count;
    struct snd_ctl_elem_id *pids;
    unsigned char reserved[50];
};
struct snd_ctl_elem_info {
    struct snd_ctl_elem_id id;
    unsigned int type;
    unsigned int access;
    unsigned int count;
    int owner;
    union {
        struct { long min, max, step; } integer;
        struct { long long min, max, step; } integer64;
        struct { unsigned int items, item; char name[64]; u64 names_ptr; unsigned int names_length; } enumerated;
        unsigned char reserved[128];
    } value;
    unsigned char reserved[64];
};
struct snd_ctl_elem_value {
    struct snd_ctl_elem_id id;
    unsigned int indirect;
    union {
        long value[128];
        long long value64[64];
        unsigned int item[128];
        unsigned char data[512];
    } value;
    unsigned char reserved[128];
};
_Static_assert(sizeof(struct snd_ctl_elem_id) == 64, "elem_id size");
_Static_assert(sizeof(struct snd_ctl_elem_list) == 80, "elem_list size");
_Static_assert(sizeof(struct snd_ctl_elem_info) == 272, "elem_info size");
_Static_assert(sizeof(struct snd_ctl_elem_value) == 1224, "elem_value size");

#define SNDRV_CTL_IOCTL_PVERSION  _IOR('U', 0x00, int)
#define SNDRV_CTL_IOCTL_ELEM_LIST _IOWR('U', 0x10, struct snd_ctl_elem_list)
#define SNDRV_CTL_IOCTL_ELEM_INFO _IOWR('U', 0x11, struct snd_ctl_elem_info)
#define SNDRV_CTL_IOCTL_ELEM_READ _IOWR('U', 0x12, struct snd_ctl_elem_value)
#define SNDRV_CTL_IOCTL_ELEM_WRITE _IOWR('U', 0x13, struct snd_ctl_elem_value)

#define ELEM_TYPE_BOOLEAN    1
#define ELEM_TYPE_INTEGER    2
#define ELEM_TYPE_ENUMERATED 3
#define ELEM_TYPE_BYTES      4
#define ELEM_TYPE_IEC958     5
#define ELEM_TYPE_INTEGER64  6

static const char *type_name(unsigned int t)
{
    switch (t) {
    case ELEM_TYPE_BOOLEAN: return "BOOLEAN";
    case ELEM_TYPE_INTEGER: return "INTEGER";
    case ELEM_TYPE_ENUMERATED: return "ENUMERATED";
    case ELEM_TYPE_BYTES: return "BYTES";
    case ELEM_TYPE_IEC958: return "IEC958";
    case ELEM_TYPE_INTEGER64: return "INTEGER64";
    default: return "OTHER";
    }
}

struct snd_mask { u32 bits[8]; };
struct snd_interval {
    unsigned int min, max;
    unsigned int openmin:1, openmax:1, integer:1, empty:1;
};
#define HW_FIRST_MASK     0
#define HW_LAST_MASK      2
#define HW_FIRST_INTERVAL 8
#define HW_LAST_INTERVAL  19
#define HW_PARAM_ACCESS     0
#define HW_PARAM_FORMAT     1
#define HW_PARAM_SUBFORMAT  2
#define HW_PARAM_SAMPLE_BITS 8
#define HW_PARAM_CHANNELS   10
#define HW_PARAM_RATE       11
#define HW_PARAM_PERIOD_TIME 12
#define HW_PARAM_PERIOD_SIZE 13
#define HW_PARAM_PERIODS    15
#define HW_PARAM_BUFFER_SIZE 17

struct snd_pcm_hw_params {
    unsigned int flags;
    struct snd_mask masks[HW_LAST_MASK - HW_FIRST_MASK + 1];
    struct snd_mask mres[5];
    struct snd_interval intervals[HW_LAST_INTERVAL - HW_FIRST_INTERVAL + 1];
    struct snd_interval ires[9];
    unsigned int rmask, cmask, info, msbits, rate_num, rate_den;
    unsigned long fifo_size;
    unsigned char sync[16];
    unsigned char reserved[48];
};
struct snd_pcm_sw_params {
    int tstamp_mode;
    unsigned int period_step;
    unsigned int sleep_min;
    unsigned long avail_min;
    unsigned long xfer_align;
    unsigned long start_threshold;
    unsigned long stop_threshold;
    unsigned long silence_threshold;
    unsigned long silence_size;
    unsigned long boundary;
    unsigned int proto;
    unsigned int tstamp_type;
    unsigned char reserved[56];
};
struct snd_pcm_info {
    unsigned int device, subdevice;
    int stream, card;
    unsigned char id[64];
    unsigned char name[80];
    unsigned char subname[32];
    int dev_class, dev_subclass;
    unsigned int subdevices_count, subdevices_avail;
    unsigned char pad1[16];
    unsigned char reserved[64];
};
_Static_assert(sizeof(struct snd_mask) == 32, "snd_mask");
_Static_assert(sizeof(struct snd_interval) == 12, "snd_interval");
_Static_assert(sizeof(struct snd_pcm_hw_params) == 608, "hw_params size");
_Static_assert(sizeof(struct snd_pcm_sw_params) == 136, "sw_params size");
_Static_assert(sizeof(struct snd_pcm_info) == 288, "pcm_info size");

#define SNDRV_PCM_IOCTL_PVERSION   _IOR('A', 0x00, int)
#define SNDRV_PCM_IOCTL_INFO       _IOR('A', 0x01, struct snd_pcm_info)
#define SNDRV_PCM_IOCTL_HW_REFINE  _IOWR('A', 0x10, struct snd_pcm_hw_params)
#define SNDRV_PCM_IOCTL_HW_PARAMS  _IOWR('A', 0x11, struct snd_pcm_hw_params)
#define SNDRV_PCM_IOCTL_SW_PARAMS  _IOWR('A', 0x13, struct snd_pcm_sw_params)
#define SNDRV_PCM_IOCTL_PREPARE    _IO('A', 0x40)
#define SNDRV_PCM_IOCTL_RESET      _IO('A', 0x41)
#define SNDRV_PCM_IOCTL_START      _IO('A', 0x42)
#define SNDRV_PCM_IOCTL_DROP       _IO('A', 0x43)

#define ACCESS_RW_INTERLEAVED 3
#define FORMAT_S16_LE         2
#define SUBFORMAT_STD         0

/* ---------------- numeric parsing ---------------- */
static int is_num_str(const char *s)
{
    if (!s || !*s) return 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
    }
    return 1;
}
static long parse_long(const char *s)
{
    int neg = 0;
    long v = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return neg ? -v : v;
}

/* ---------------- mixer control helpers ---------------- */
static int ctl_open(void)
{
    int fd = sys_open("/dev/snd/controlC0", O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) fail_errno("open /dev/snd/controlC0", fd);
    return fd;
}

static int get_elem_info(int fd, unsigned int numid, struct snd_ctl_elem_info *info)
{
    memset(info, 0, sizeof(*info));
    info->id.numid = numid;
    long r = sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, info);
    if (r < 0) return (int)r;
    return 0;
}

static int read_elem(int fd, unsigned int numid, struct snd_ctl_elem_value *val, unsigned int *type)
{
    struct snd_ctl_elem_info info;
    int r = get_elem_info(fd, numid, &info);
    if (r) return r;
    if (type) *type = info.type;
    memset(val, 0, sizeof(*val));
    val->id = info.id;
    r = sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, val);
    return (int)r;
}

static void print_elem_value(unsigned int numid, unsigned int type, unsigned int count, struct snd_ctl_elem_value *val)
{
    char namebuf[45];
    memcpy(namebuf, val->id.name, 44);
    namebuf[44] = 0;
    out_u32(numid);
    outs("|");
    outs(type_name(type));
    outs("|");
    out_u32(count);
    outs("|");
    if (type == ELEM_TYPE_INTEGER || type == ELEM_TYPE_BOOLEAN || type == ELEM_TYPE_INTEGER64) {
        for (unsigned int i = 0; i < count && i < 128; i++) {
            if (i) outs(",");
            if (type == ELEM_TYPE_INTEGER64) out_i64((long)val->value.value64[i]);
            else out_i64(val->value.value[i]);
        }
    } else if (type == ELEM_TYPE_ENUMERATED) {
        for (unsigned int i = 0; i < count && i < 128; i++) {
            if (i) outs(",");
            out_u32(val->value.item[i]);
        }
    } else {
        outs("(unsupported-type)");
    }
    outs("\n");
}

static int cmd_list(void)
{
    int fd = ctl_open();
    if (fd < 0) return 2;
    int ver = 0;
    sys_ioctl(fd, SNDRV_CTL_IOCTL_PVERSION, &ver);

    struct snd_ctl_elem_list el;
    memset(&el, 0, sizeof(el));
    long r = sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &el);
    if (r < 0) { fail_errno("ELEM_LIST(count)", r); sys_close(fd); return 3; }

    unsigned int count = el.count;
    if (!count) { sys_close(fd); return 0; }
    size_t bytes = (size_t)(count + 8) * sizeof(struct snd_ctl_elem_id);
    long m = (long)sys_mmap(NULL, (long)bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m < 0) { fail_errno("mmap", m); sys_close(fd); return 4; }
    struct snd_ctl_elem_id *ids = (struct snd_ctl_elem_id *)m;

    memset(&el, 0, sizeof(el));
    el.offset = 0;
    el.space = count + 8;
    el.pids = ids;
    r = sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &el);
    if (r < 0) { fail_errno("ELEM_LIST(ids)", r); sys_close(fd); return 3; }

    unsigned int used = el.used < el.count ? el.used : el.count;
    unsigned int shown = 0;
    for (unsigned int i = 0; i < used; i++) {
        unsigned int numid = ids[i].numid;
        if (!numid) continue;
        struct snd_ctl_elem_info info;
        if (get_elem_info(fd, numid, &info) != 0) continue;
        char nb[45];
        memcpy(nb, ids[i].name, 44);
        nb[44] = 0;
        out_u32(numid);
        outs("|");
        outs(type_name(info.type));
        outs("|");
        out_u32(info.count);
        outs("|");
        outs(nb);
        outs("\n");
        shown++;
    }
    sys_close(fd);
    return shown ? 0 : 5;
}

static int cmd_get(unsigned int numid)
{
    int fd = ctl_open();
    if (fd < 0) return 2;
    struct snd_ctl_elem_value val;
    unsigned int type = 0;
    int r = read_elem(fd, numid, &val, &type);
    if (r < 0) { fail_errno("ELEM_READ", r); sys_close(fd); return 3; }
    struct snd_ctl_elem_info info;
    get_elem_info(fd, numid, &info);
    print_elem_value(numid, type, info.count, &val);
    sys_close(fd);
    return 0;
}

static int cmd_info(unsigned int numid)
{
    int fd = ctl_open();
    if (fd < 0) return 2;
    struct snd_ctl_elem_info info;
    int r = get_elem_info(fd, numid, &info);
    if (r) { fail_errno("ELEM_INFO", r); sys_close(fd); return 3; }
    outs("numid="); out_u32(numid);
    outs(" type="); outs(type_name(info.type));
    outs(" access=0x"); {
        /* hex access in decimal for simplicity */ out_u32(info.access);
    }
    outs(" count="); out_u32(info.count);
    if (info.type == ELEM_TYPE_INTEGER || info.type == ELEM_TYPE_BOOLEAN) {
        outs(" min="); out_i64(info.value.integer.min);
        outs(" max="); out_i64(info.value.integer.max);
    } else if (info.type == ELEM_TYPE_ENUMERATED) {
        unsigned int items = info.value.enumerated.items;
        outs(" items="); out_u32(items);
        outs("\n");
        for (unsigned int i = 0; i < items && i < 64; i++) {
            struct snd_ctl_elem_info ei;
            memset(&ei, 0, sizeof(ei));
            ei.id.numid = numid;
            ei.value.enumerated.item = i;
            if (sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &ei) == 0) {
                char eb[65];
                memcpy(eb, ei.value.enumerated.name, 64);
                eb[64] = 0;
            outs("  "); out_u32(i); outs(": "); outs(eb); outs("\n");
            }
        }
        sys_close(fd);
        return 0;
    }
    outs("\n");
    sys_close(fd);
    return 0;
}

static int cmd_set(unsigned int numid, int argc, char **argv)
{
    int fd = ctl_open();
    if (fd < 0) return 2;
    struct snd_ctl_elem_info info;
    int r = get_elem_info(fd, numid, &info);
    if (r) { fail_errno("ELEM_INFO", r); sys_close(fd); return 3; }

    struct snd_ctl_elem_value val;
    memset(&val, 0, sizeof(val));
    val.id = info.id;

    unsigned int count = info.count;
    if (count == 0) count = 1;

    if (info.type == ELEM_TYPE_ENUMERATED) {
        unsigned int items = info.value.enumerated.items;
        unsigned int chosen = 0;
        int found = 0;
        const char *arg = argv[0];
        if (is_num_str(arg)) {
            unsigned long v = 0;
            for (const char *p = arg; *p; p++) v = v * 10 + (unsigned)(*p - '0');
            if (v >= items) {
                errs("ERROR: enum value out of range\n");
                sys_close(fd);
                return 4;
            }
            chosen = (unsigned int)v;
            found = 1;
        } else {
            for (unsigned int i = 0; i < items && i < 128; i++) {
                struct snd_ctl_elem_info ei;
                memset(&ei, 0, sizeof(ei));
                ei.id.numid = numid;
                ei.value.enumerated.item = i;
                if (sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &ei) == 0) {
                    char eb[65];
                    memcpy(eb, ei.value.enumerated.name, 64);
                    eb[64] = 0;
                    if (xstrcmp(eb, arg) == 0 || xstrcasecmp(eb, arg) == 0) {
                        chosen = i;
                        found = 1;
                        break;
                    }
                }
            }
        }
        if (!found) {
            errs("ERROR: enum label not found: ");
            errs(arg);
            errs(" (try 'info ");
            errs("numid");
            errs("' for choices)\n");
            sys_close(fd);
            return 5;
        }
        for (unsigned int i = 0; i < count && i < 128; i++)
            val.value.item[i] = chosen;
    } else if (info.type == ELEM_TYPE_INTEGER || info.type == ELEM_TYPE_BOOLEAN) {
        long v0 = parse_long(argv[0]);
        for (unsigned int i = 0; i < count && i < 128; i++)
            val.value.value[i] = (i < (unsigned int)argc) ? parse_long(argv[i]) : v0;
    } else if (info.type == ELEM_TYPE_INTEGER64) {
        for (unsigned int i = 0; i < count && i < 64; i++)
            val.value.value64[i] = (i < (unsigned int)argc) ? parse_long(argv[i]) : parse_long(argv[0]);
    } else {
        errs("ERROR: set supports only BOOLEAN/INTEGER/INTEGER64/ENUMERATED\n");
        sys_close(fd);
        return 6;
    }

    r = (int)sys_ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val);
    if (r < 0) { fail_errno("ELEM_WRITE", r); sys_close(fd); return 7; }

    struct snd_ctl_elem_value rb;
    unsigned int rtype = 0;
    if (read_elem(fd, numid, &rb, &rtype) == 0) {
        print_elem_value(numid, rtype, count, &rb);
    }
    sys_close(fd);
    return 0;
}

/* ---------------- PCM helpers ---------------- */
static void param_init(struct snd_pcm_hw_params *p)
{
    memset(p, 0, sizeof(*p));
    for (int i = 0; i < 3; i++)
        for (int b = 0; b < 8; b++) p->masks[i].bits[b] = 0xffffffffU;
    for (int i = 0; i < (int)(HW_LAST_INTERVAL - HW_FIRST_INTERVAL + 1); i++) {
        p->intervals[i].min = 0;
        p->intervals[i].max = 0xffffffffU;
        p->intervals[i].openmin = 0;
        p->intervals[i].openmax = 0;
        p->intervals[i].integer = 0;
        p->intervals[i].empty = 0;
    }
    p->rmask = 0xffffffffU;
}

static void param_set_mask(struct snd_pcm_hw_params *p, int param, unsigned int bit)
{
    struct snd_mask *m = &p->masks[param - HW_FIRST_MASK];
    for (int i = 0; i < 8; i++) m->bits[i] = 0;
    m->bits[bit >> 5] |= (1U << (bit & 31));
}

static int param_mask_test(const struct snd_pcm_hw_params *p, int param, unsigned int bit)
{
    const struct snd_mask *m = &p->masks[param - HW_FIRST_MASK];
    return (m->bits[bit >> 5] >> (bit & 31)) & 1U;
}

static void param_set_int(struct snd_pcm_hw_params *p, int param, unsigned int val)
{
    struct snd_interval *iv = &p->intervals[param - HW_FIRST_INTERVAL];
    iv->min = val;
    iv->max = val;
    iv->openmin = 0;
    iv->openmax = 0;
    iv->integer = 1;
    iv->empty = 0;
}

static struct snd_interval *param_int(struct snd_pcm_hw_params *p, int param)
{
    return &p->intervals[param - HW_FIRST_INTERVAL];
}

static int build_pcm_path(char *buf, int dev_num, char dir)
{
    const char *base = "/dev/snd/pcmC0D";
    int i = 0;
    while (base[i]) { buf[i] = base[i]; i++; }
    if (dev_num >= 10) { buf[i++] = (char)('0' + (dev_num / 10) % 10); }
    buf[i++] = (char)('0' + (dev_num % 10));
    buf[i++] = dir;
    buf[i] = 0;
    return i;
}

static int cmd_pcm_info(int dev_num, char dir_arg)
{
    char dirs[2];
    int ndirs = 0;
    if (dir_arg == 'p' || dir_arg == 'c') dirs[ndirs++] = dir_arg;
    else { dirs[ndirs++] = 'p'; dirs[ndirs++] = 'c'; }

    int any_ok = 0;
    for (int d = 0; d < ndirs; d++) {
        char path[64];
        build_pcm_path(path, dev_num, dirs[d]);
        int fd = sys_open(path, (dirs[d] == 'p' ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC, 0);
        if (fd < 0) {
            errs("INFO: cannot open ");
            errs(path);
            errs(" errno=");
            char eb[12]; int k = 0; long v = -fd;
            while (v) { eb[k++] = (char)('0' + (v % 10)); v /= 10; }
            while (k) { char c = eb[--k]; sys_write(2, &c, 1); }
            errs("\n");
            continue;
        }
        struct snd_pcm_info pi;
        memset(&pi, 0, sizeof(pi));
        long r = sys_ioctl(fd, SNDRV_PCM_IOCTL_INFO, &pi);
        int ver = 0;
        sys_ioctl(fd, SNDRV_PCM_IOCTL_PVERSION, &ver);

        struct snd_pcm_hw_params hp;
        param_init(&hp);
        long rr = sys_ioctl(fd, SNDRV_PCM_IOCTL_HW_REFINE, &hp);
        outs("node=");
        outs(path);
        if (r >= 0) {
            char nb[81];
            memcpy(nb, pi.name, 80); nb[80] = 0;
            outs(" name=");
            outs(nb);
        }
        outs(" pversion=0x"); out_u32((unsigned int)ver);
        if (rr >= 0) {
            struct snd_interval *ch = param_int(&hp, HW_PARAM_CHANNELS);
            struct snd_interval *rt = param_int(&hp, HW_PARAM_RATE);
            struct snd_interval *bs = param_int(&hp, HW_PARAM_BUFFER_SIZE);
            struct snd_interval *ps = param_int(&hp, HW_PARAM_PERIOD_SIZE);
            outs(" channels=");
            out_int_pair(ch->min, ch->max);
            outs(" rate=");
            out_int_pair(rt->min, rt->max);
            outs(" period_size=");
            out_int_pair(ps->min, ps->max);
            outs(" buffer_size=");
            out_int_pair(bs->min, bs->max);
            outs(" s16le=");
            out_u32(param_mask_test(&hp, HW_PARAM_FORMAT, FORMAT_S16_LE) ? 1 : 0);
        } else {
            fail_errno("HW_REFINE", rr);
        }
        outs("\n");
        sys_close(fd);
        any_ok = 1;
    }
    return any_ok ? 0 : 3;
}

static void make_sine(short *buf, unsigned int frames, unsigned int channels,
                      unsigned int rate, unsigned int freq, unsigned long *phase_acc)
{
    /* 256-phase index via fixed point (phase_acc in units of 1/2^32 of a cycle) */
    unsigned long inc = (unsigned long)(((u64)freq << 32) / rate);
    unsigned long ph = *phase_acc;
    for (unsigned int f = 0; f < frames; f++) {
        unsigned int pos = (unsigned int)((ph >> 24) & 0xff); /* 0..255 */
        unsigned int frac = (unsigned int)((ph >> 16) & 0xff); /* 0..255 */
        /* map 0..255 to quarter wave */
        unsigned int quadrant = pos >> 6; /* 0..3 */
        unsigned int off = pos & 63;      /* 0..63 */
        long a, b;
        if (quadrant == 0) { a = SINE_Q[off]; b = SINE_Q[off + 1]; }
        else if (quadrant == 1) { a = SINE_Q[64 - off]; b = SINE_Q[64 - off - 1]; }
        else if (quadrant == 2) { a = -SINE_Q[off]; b = -SINE_Q[off + 1]; }
        else { a = -SINE_Q[64 - off]; b = -SINE_Q[64 - off - 1]; }
        long s = a + ((b - a) * (long)frac) / 256L;
        /* amplitude ~11000 (~ -9.5 dBFS) */
        short sample = (short)((s * 11000L) / 32767L);
        for (unsigned int c = 0; c < channels; c++) buf[f * channels + c] = sample;
        ph += inc;
    }
    *phase_acc = ph;
}

static int setup_pcm(int fd, int is_play, unsigned int rate, unsigned int channels,
                     unsigned int *out_period, unsigned int *out_buffer)
{
    struct snd_pcm_hw_params hp;
    param_init(&hp);
    param_set_mask(&hp, HW_PARAM_ACCESS, ACCESS_RW_INTERLEAVED);
    param_set_mask(&hp, HW_PARAM_FORMAT, FORMAT_S16_LE);
    param_set_mask(&hp, HW_PARAM_SUBFORMAT, SUBFORMAT_STD);
    param_set_int(&hp, HW_PARAM_CHANNELS, channels);
    param_set_int(&hp, HW_PARAM_RATE, rate);

    long r = sys_ioctl(fd, SNDRV_PCM_IOCTL_HW_REFINE, &hp);
    if (r < 0) { fail_errno("HW_REFINE(rate/ch/fmt)", r); return -1; }

    unsigned int ps_min = param_int(&hp, HW_PARAM_PERIOD_SIZE)->min;
    unsigned int ps_max = param_int(&hp, HW_PARAM_PERIOD_SIZE)->max;
    unsigned int bs_min = param_int(&hp, HW_PARAM_BUFFER_SIZE)->min;
    unsigned int bs_max = param_int(&hp, HW_PARAM_BUFFER_SIZE)->max;
    if (ps_min < 32) ps_min = 32;
    if (ps_min > ps_max) ps_min = ps_max;
    /* Prefer a power-of-two period near 1024 within refined range */
    unsigned int period = ps_min;
    unsigned int target_p = rate / 50; /* ~20ms */
    if (target_p < ps_min) target_p = ps_min;
    if (target_p > ps_max) target_p = ps_max;
    unsigned int pow2 = 1;
    while (pow2 * 2 <= target_p) pow2 *= 2;
    if (pow2 >= ps_min && pow2 <= ps_max) period = pow2;

    unsigned int buf = period * 4;
    if (buf < bs_min) {
        unsigned int bpow = bs_min;
        unsigned int p2 = 1;
        while (p2 * 2 <= bpow) p2 *= 2;
        if (p2 * 2 == bpow) bpow = p2;
        buf = bpow;
        if (buf < bs_min) buf = period;
        while (buf < bs_min && buf <= bs_max / 2) buf *= 2;
    }
    if (buf < period) buf = period;
    if (buf > bs_max) buf = bs_max;

    param_set_int(&hp, HW_PARAM_PERIOD_SIZE, period);
    param_set_int(&hp, HW_PARAM_BUFFER_SIZE, buf);

    r = sys_ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp);
    if (r < 0) { fail_errno("HW_PARAMS", r); return -2; }

    /* Read back actual period/buffer sizes from kernel-approved params */
    unsigned int actual_ps = param_int(&hp, HW_PARAM_PERIOD_SIZE)->min;
    unsigned int actual_bs = param_int(&hp, HW_PARAM_BUFFER_SIZE)->min;
    if (actual_ps == 0) actual_ps = period;
    if (actual_bs < actual_ps) actual_bs = buf >= actual_ps ? buf : actual_ps * 4;

    struct snd_pcm_sw_params sp;
    memset(&sp, 0, sizeof(sp));
    sp.tstamp_mode = 0;
    sp.period_step = 1;
    sp.avail_min = actual_ps;
    sp.xfer_align = 1;
    sp.start_threshold = is_play ? actual_ps : 1;
    sp.stop_threshold = actual_bs;
    unsigned long boundary = actual_bs;
    while (boundary <= 0x20000000UL) boundary *= 2;
    sp.boundary = boundary;
    r = sys_ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sp);
    if (r < 0) {
        errs("WARN: SW_PARAMS returned errno=");
        out_u32((unsigned int)(-r));
        outs("\n");
    }

    *out_period = actual_ps;
    *out_buffer = actual_bs;

    r = sys_ioctl(fd, SNDRV_PCM_IOCTL_PREPARE, 0);
    if (r < 0) { fail_errno("PREPARE", r); return -3; }
    return 0;
}

static int cmd_play(int dev_num, unsigned int rate, unsigned int channels,
                    unsigned int seconds, unsigned int freq)
{
    char path[64];
    build_pcm_path(path, dev_num, 'p');
    int fd = sys_open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) { fail_errno("open pcm playback", fd); return 2; }

    unsigned int period = 0, buffer = 0;
    int r = setup_pcm(fd, 1, rate, channels, &period, &buffer);
    if (r) { sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0); sys_close(fd); return 3; }

    outs("PLAY_SETUP|period="); out_u32(period);
    outs("|buffer="); out_u32(buffer);
    outs("|rate="); out_u32(rate);
    outs("|channels="); out_u32(channels);
    outs("\n");

    static short pcm_buf[8192 * 4];
    unsigned int chunk_frames = period;
    if (chunk_frames > 8192) chunk_frames = 8192;
    unsigned long total_target = (unsigned long)rate * seconds;
    unsigned long total_written = 0;
    unsigned long phase = 0;
    unsigned int xruns = 0, timeouts = 0;
    int started = 0;
    long off = 0, cur_bytes = 0;
    long fbytes = (long)(channels * 2);

    while (total_written < total_target) {
        if (off >= cur_bytes) {
            unsigned long rem = total_target - total_written;
            unsigned int cf = rem < (unsigned long)chunk_frames ? (unsigned int)rem : chunk_frames;
            make_sine(pcm_buf, cf, channels, rate, freq, &phase);
            cur_bytes = (long)cf * fbytes;
            off = 0;
        }
        long w = sys_write(fd, (char *)pcm_buf + off, cur_bytes - off);
        if (w > 0) {
            off += w;
            total_written += (unsigned long)w / (unsigned long)fbytes;
            if (!started) {
                sys_ioctl(fd, SNDRV_PCM_IOCTL_START, 0);
                started = 1;
            }
        } else if (w == -11 /* EAGAIN */) {
            int pr = poll_wait(fd, 4 /* POLLOUT */, 200);
            if (pr <= 0) {
                timeouts++;
                if (timeouts > 20) break;
            }
        } else if (w == -32 /* EPIPE */) {
            xruns++;
            sys_ioctl(fd, SNDRV_PCM_IOCTL_PREPARE, 0);
            started = 0;
        } else if (w == -4 /* EINTR */) {
            continue;
        } else {
            fail_errno("pcm write", w);
            sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0);
            sys_close(fd);
            return 4;
        }
    }
    sleep_ms(30);
    sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0);
    sys_close(fd);
    outs("PLAY_DONE|frames="); out_u64_dec(total_written);
    outs("|target="); out_u64_dec(total_target);
    outs("|xruns="); out_u32(xruns);
    outs("|timeouts="); out_u32(timeouts);
    outs("\n");
    if (timeouts > 20 && total_written == 0) return 5;
    return 0;
}

static void out_u64_dec(unsigned long u)
{
    char b[24];
    int i = 0;
    if (!u) { outs("0"); return; }
    while (u) { b[i++] = (char)('0' + (u % 10)); u /= 10; }
    while (i) { char c = b[--i]; sys_write(1, &c, 1); }
}

static void put_le16(u8 *p, unsigned int v) { p[0] = (u8)(v & 0xff); p[1] = (u8)((v >> 8) & 0xff); }
static void put_le32(u8 *p, unsigned int v)
{
    p[0] = (u8)(v & 0xff); p[1] = (u8)((v >> 8) & 0xff);
    p[2] = (u8)((v >> 16) & 0xff); p[3] = (u8)((v >> 24) & 0xff);
}
static void fill_wav_hdr(u8 *h, unsigned int data_bytes, unsigned int rate, unsigned int channels)
{
    memcpy(h, "RIFF", 4);
    put_le32(h + 4, 36 + data_bytes);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    put_le32(h + 16, 16);
    put_le16(h + 20, 1);
    put_le16(h + 22, channels);
    put_le32(h + 24, rate);
    put_le32(h + 28, rate * channels * 2);
    put_le16(h + 32, channels * 2);
    put_le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put_le32(h + 40, data_bytes);
}

static int cmd_rec(int dev_num, unsigned int rate, unsigned int channels,
                   unsigned int seconds, const char *out_path)
{
    char pcm_path[64];
    build_pcm_path(pcm_path, dev_num, 'c');
    int fd = sys_open(pcm_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) { fail_errno("open pcm capture", fd); return 2; }

    unsigned int period = 0, buffer = 0;
    int r = setup_pcm(fd, 0, rate, channels, &period, &buffer);
    if (r) { sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0); sys_close(fd); return 3; }

    int ofd = sys_open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (ofd < 0) { fail_errno("open output wav", ofd); sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0); sys_close(fd); return 6; }

    unsigned long target_bytes = (unsigned long)rate * channels * 2 * seconds;
    u8 hdr[44];
    fill_wav_hdr(hdr, (unsigned int)target_bytes, rate, channels);
    if (sys_write(ofd, hdr, 44) != 44) {
        errs("ERROR: writing WAV header failed\n");
        sys_close(ofd);
        sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0);
        sys_close(fd);
        return 7;
    }

    static u8 rec_buf[32768];
    unsigned long chunk = (unsigned long)period * channels * 2;
    if (chunk > sizeof(rec_buf)) chunk = sizeof(rec_buf);
    if (chunk < channels * 2) chunk = channels * 2;

    sys_ioctl(fd, SNDRV_PCM_IOCTL_START, 0);

    unsigned long got = 0;
    unsigned int xruns = 0, timeouts = 0;
    while (got < target_bytes) {
        long want = (long)((target_bytes - got) < chunk ? (target_bytes - got) : chunk);
        long n = sys_read(fd, rec_buf, want);
        if (n > 0) {
            long off = 0;
            while (off < n) {
                long w = sys_write(ofd, rec_buf + off, n - off);
                if (w <= 0) {
                    if (w == -4) continue;
                    fail_errno("write wav data", w);
                    sys_close(ofd);
                    sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0);
                    sys_close(fd);
                    return 7;
                }
                off += w;
            }
            got += (unsigned long)n;
        } else if (n == -11 /* EAGAIN */) {
            int pr = poll_wait(fd, 1 /* POLLIN */, 200);
            if (pr <= 0) {
                timeouts++;
                if (timeouts > 20) break;
            }
        } else if (n == -32 /* EPIPE */) {
            xruns++;
            sys_ioctl(fd, SNDRV_PCM_IOCTL_PREPARE, 0);
            sys_ioctl(fd, SNDRV_PCM_IOCTL_START, 0);
        } else if (n == -4 /* EINTR */) {
            continue;
        } else {
            fail_errno("pcm read", n);
            break;
        }
    }

    sys_ioctl(fd, SNDRV_PCM_IOCTL_DROP, 0);
    sys_close(fd);

    /* Update header with actual byte count */
    fill_wav_hdr(hdr, (unsigned int)got, rate, channels);
    sys_lseek(ofd, 0, 0);
    sys_write(ofd, hdr, 44);
    sys_close(ofd);

    outs("REC_DONE|bytes="); out_u64_dec(got);
    outs("|expected="); out_u64_dec(target_bytes);
    outs("|rate="); out_u32(rate);
    outs("|channels="); out_u32(channels);
    outs("|xruns="); out_u32(xruns);
    outs("|timeouts="); out_u32(timeouts);
    outs("\n");

    if (got == 0 || timeouts > 20) return 8;
    return 0;
}

static int usage(void)
{
    errs("Usage:\n"
         "  alsa_tool list\n"
         "  alsa_tool get <numid>\n"
         "  alsa_tool info <numid>\n"
         "  alsa_tool set <numid> <v0|label> [v1...]\n"
         "  alsa_tool pcm-info <dev_num>[p|c]\n"
         "  alsa_tool play <dev_num> <rate> <channels> <seconds> <freq_hz>\n"
         "  alsa_tool rec <dev_num> <rate> <channels> <seconds> <out.wav>\n");
    return 1;
}

int main(long argc, char **argv)
{
    if (argc < 2) return usage();
    const char *cmd = argv[1];
    if (xstrcmp(cmd, "list") == 0) return cmd_list();
    if (xstrcmp(cmd, "get") == 0 && argc >= 3) return cmd_get((unsigned int)parse_long(argv[2]));
    if (xstrcmp(cmd, "info") == 0 && argc >= 3) return cmd_info((unsigned int)parse_long(argv[2]));
    if (xstrcmp(cmd, "set") == 0 && argc >= 4) return cmd_set((unsigned int)parse_long(argv[2]), (int)(argc - 3), argv + 3);
    if (xstrcmp(cmd, "pcm-info") == 0 && argc >= 3) {
        const char *s = argv[2];
        unsigned int n = 0;
        while (*s >= '0' && *s <= '9') { n = n * 10 + (unsigned)(*s - '0'); s++; }
        char dir = (*s == 'p' || *s == 'c') ? *s : 0;
        return cmd_pcm_info((int)n, dir);
    }
    if (xstrcmp(cmd, "play") == 0 && argc >= 7)
        return cmd_play((int)parse_long(argv[2]), (unsigned int)parse_long(argv[3]),
                        (unsigned int)parse_long(argv[4]), (unsigned int)parse_long(argv[5]),
                        (unsigned int)parse_long(argv[6]));
    if (xstrcmp(cmd, "rec") == 0 && argc >= 7)
        return cmd_rec((int)parse_long(argv[2]), (unsigned int)parse_long(argv[3]),
                       (unsigned int)parse_long(argv[4]), (unsigned int)parse_long(argv[5]), argv[6]);
    return usage();
}

#ifndef ALSA_MOCK_TEST
#ifdef __aarch64__
__asm__(
    ".global _start\n"
    "_start:\n"
    "    mov x29, #0\n"
    "    mov x30, #0\n"
    "    ldr x0, [sp]\n"
    "    add x1, sp, #8\n"
    "    bl main\n"
    "    mov x8, #94\n"
    "    svc #0\n"
    "    b .\n"
);
#elif defined(__x86_64__)
__asm__(
    ".global _start\n"
    "_start:\n"
    "    xor %rbp, %rbp\n"
    "    mov (%rsp), %rdi\n"
    "    lea 8(%rsp), %rsi\n"
    "    and $-16, %rsp\n"
    "    call main\n"
    "    mov %eax, %edi\n"
    "    mov $231, %eax\n"
    "    syscall\n"
    "    hlt\n"
);
#endif
#endif
