// SPDX-License-Identifier: GPL-2.0
/*
 * Tiny freestanding static ARM64 helper for read-only VIDIOC_QUERYCAP only.
 * No libc needed: talks directly via Linux ARM64 SVC syscalls so it runs on
 * Android bionic, Redroid, or minimal shells without any shared library.
 *
 * Usage: v4l2-querycap /dev/video0 [/dev/v4l-subdev0 ...]
 * Output: one JSON object per line on stdout. Only open(O_RDONLY) and
 * VIDIOC_QUERYCAP (0x80685600) are ever issued; no format/stream/control calls.
 */

typedef unsigned int u32;
typedef unsigned long u64;

#define AT_FDCWD		-100
#define O_RDONLY		0
#define O_CLOEXEC		02000000

#define __NR_openat		56
#define __NR_close		57
#define __NR_ioctl		29
#define __NR_write		64

struct v4l2_capability_local {
	char driver[16];
	char card[32];
	char bus_info[32];
	u32 version;
	u32 capabilities;
	u32 device_caps;
	u32 reserved[3];
};

/* _IOR('V', 0, struct v4l2_capability) with size 104 -> 0x80685600 */
#define VIDIOC_QUERYCAP_NR	0x80685600UL

static inline long sys3(long nr, long a0, long a1, long a2)
{
	register long x8 __asm__("x8") = nr;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;

	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
	return x0;
}

static inline long sys4(long nr, long a0, long a1, long a2, long a3)
{
	register long x8 __asm__("x8") = nr;
	register long x0 __asm__("x0") = a0;
	register long x1 __asm__("x1") = a1;
	register long x2 __asm__("x2") = a2;
	register long x3 __asm__("x3") = a3;

	__asm__ volatile("svc #0" : "+r"(x0)
			 : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
	return x0;
}

static u64 slen(const char *s)
{
	u64 n = 0;
	while (s[n])
		n++;
	return n;
}

static void put_str(const char *s)
{
	sys3(__NR_write, 1, (long)s, (long)slen(s));
}

static void put_buf(const char *ch, u64 n)
{
	sys3(__NR_write, 1, (long)ch, (long)n);
}

static void put_dec(unsigned long v)
{
	char b[24];
	int i = 24;

	if (v == 0) {
		put_buf("0", 1);
		return;
	}
	while (v && i > 0) {
		b[--i] = (char)('0' + (v % 10));
		v /= 10;
	}
	put_buf(b + i, (u64)(24 - i));
}

static void put_json_escaped(const char *s, u64 maxlen)
{
	static const char hex[] = "0123456789abcdef";
	u64 i = 0;
	char pair[2];
	char one;

	put_buf("\"", 1);
	while (i < maxlen && s[i]) {
		unsigned char c = (unsigned char)s[i];
		if (c == '"' || c == '\\') {
			pair[0] = '\\';
			pair[1] = (char)c;
			put_buf(pair, 2);
		} else if (c < 32 || c > 126) {
			char u[6] = { '\\', 'u', '0', '0', 0, 0 };
			u[4] = hex[(c >> 4) & 0xf];
			u[5] = hex[c & 0xf];
			put_buf(u, 6);
		} else {
			one = (char)c;
			put_buf(&one, 1);
		}
		i++;
	}
	put_buf("\"", 1);
}

static void sanitize_copy(char *dst, const char *src, unsigned long n)
{
	unsigned long i;

	for (i = 0; i < n; i++)
		dst[i] = 0;
	for (i = 0; i + 1 < n && src[i]; i++) {
		unsigned char c = (unsigned char)src[i];
		dst[i] = (c >= 32 && c < 127) ? (char)c : '?';
	}
}

static void zero_bytes(unsigned char *p, u64 n)
{
	u64 k;
	for (k = 0; k < n; k++)
		p[k] = 0;
}

static void do_one(const char *path)
{
	long fd;
	long ret;
	struct v4l2_capability_local cap;
	char dbuf[16], cbuf[32], bbuf[32];

	fd = sys4(__NR_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0);
	put_str("{\"path\":");
	put_json_escaped(path, 256);
	if (fd < 0) {
		put_str(",\"open_errno\":");
		put_dec((unsigned long)(-fd));
		put_str("}\n");
		return;
	}
	zero_bytes((unsigned char *)&cap, sizeof(cap));
	ret = sys3(__NR_ioctl, fd, VIDIOC_QUERYCAP_NR, (long)&cap);
	sys3(__NR_close, fd, 0, 0);
	if (ret < 0) {
		put_str(",\"querycap_errno\":");
		put_dec((unsigned long)(-ret));
		put_str("}\n");
		return;
	}
	sanitize_copy(dbuf, cap.driver, sizeof(dbuf));
	sanitize_copy(cbuf, cap.card, sizeof(cbuf));
	sanitize_copy(bbuf, cap.bus_info, sizeof(bbuf));
	put_str(",\"querycap\":{\"driver\":");
	put_json_escaped(dbuf, sizeof(dbuf));
	put_str(",\"card\":");
	put_json_escaped(cbuf, sizeof(cbuf));
	put_str(",\"bus_info\":");
	put_json_escaped(bbuf, sizeof(bbuf));
	put_str(",\"version\":");
	put_dec(cap.version);
	put_str(",\"capabilities\":");
	put_dec(cap.capabilities);
	put_str(",\"device_caps\":");
	put_dec(cap.device_caps);
	put_str("}}\n");
}

int v4l2_querycap_main(long argc, char **argv)
{
	long i;

	if (argc < 2) {
		put_str("{\"error\":\"usage: v4l2-querycap DEV [DEV...]\"}\n");
		return 2;
	}
	for (i = 1; i < argc; i++)
		do_one(argv[i]);
	return 0;
}
