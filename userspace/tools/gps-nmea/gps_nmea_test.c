/* Read /dev/stpgps via WMT GPS open and count/print GNSS NMEA bytes (no libc). */
typedef unsigned long size_t;
typedef long ssize_t;
typedef unsigned char u8;

#define SYS_openat 56
#define SYS_read   63
#define SYS_write  64
#define SYS_close  57
#define SYS_poll   73
#define SYS_exit   93

struct pollfd { int fd; short events; short revents; };

static long sc3(long n, long a, long b, long c)
{
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x8 __asm__("x8") = n;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
	return x0;
}

static ssize_t sys_read(int fd, void *b, size_t n) { return sc3(SYS_read, fd, (long)b, n); }
static ssize_t sys_write(int fd, const void *b, size_t n) { return sc3(SYS_write, fd, (long)b, n); }
static long sys_close(int fd) { return sc3(SYS_close, fd, 0, 0); }
static long sys_poll(struct pollfd *p, unsigned long n, int t) { return sc3(SYS_poll, (long)p, n, t); }
static void sys_exit(int c) { sc3(SYS_exit, c, 0, 0); for (;;) {} }

static void puts0(const char *s) { size_t n = 0; while (s[n]) n++; sys_write(1, s, n); }
static void put_u(unsigned long v)
{
	char b[24]; int i = 0;
	if (!v) { puts0("0"); return; }
	while (v && i < 23) { b[i++] = '0' + v % 10; v /= 10; }
	while (i) { char c[2] = { b[--i], 0 }; puts0(c); }
}

void _start_c(void)
{
	puts0("GPS_NMEA_TEST START\n");
	int fd = (int)sc3(SYS_openat, -100, (long)"/dev/stpgps", 0x80802 /* O_RDWR|O_NONBLOCK|O_CLOEXEC */);
	if (fd < 0) {
		puts0("GPS_OPEN_FAIL ret=");
		put_u((unsigned long)(-fd));
		puts0("\n");
		sys_exit(1);
	}
	puts0("GPS_OPEN_OK fd=");
	put_u((unsigned long)fd);
	puts0("\n");

	long total = 0;
	int polls_with_data = 0;
	for (int sec = 0; sec < 10; sec++) {
		for (int it = 0; it < 10; it++) {
			struct pollfd p = { fd, 1, 0 };
			long r = sys_poll(&p, 1, 90);
			if (r > 0 && (p.revents & 1)) {
				u8 buf[512];
				ssize_t n = sys_read(fd, buf, sizeof(buf) - 1);
				if (n > 0) {
					buf[n] = 0;
					total += n;
					polls_with_data++;
					/* Forward printable NMEA/ASCII lines to stdout (bounded) */
					if (total < 8192) {
						sys_write(1, buf, (size_t)n);
						sys_write(1, "\n", 1);
					}
				}
			}
		}
	}
	puts0("\nGPS_STREAM_SUMMARY total_bytes=");
	put_u((unsigned long)total);
	puts0(" data_reads=");
	put_u((unsigned long)polls_with_data);
	puts0("\n");
	long cr = sys_close(fd);
	puts0("GPS_CLOSE_DONE rc=");
	put_u((unsigned long)cr);
	puts0("\n");
	puts0(total > 0 ? "GPS_STREAM_PASS\n" : "GPS_STREAM_EMPTY\n");
	sys_exit(total > 0 ? 0 : 2);
}

__asm__(".global _start\n_start:\nmov x0, sp\nbl _start_c\nb .\n");
