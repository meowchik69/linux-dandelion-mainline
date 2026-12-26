typedef unsigned long size_t;
typedef long ssize_t;
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

#define SYS_read      63
#define SYS_write     64
#define SYS_openat    56
#define SYS_close     57
#define SYS_poll      73
#define SYS_nanosleep 101
#define SYS_ioctl     29
#define SYS_socket    198
#define SYS_bind      200
#define SYS_exit      93

#define AF_BLUETOOTH 31
#define SOCK_RAW     3
#define BTPROTO_HCI  1

#define HCI_CHANNEL_USER 1
#define HCIDEVUP   0x400448c9UL
#define HCIDEVDOWN 0x400448caUL

#define POLLIN 0x0001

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

struct timespec {
	long tv_sec;
	long tv_nsec;
};

static long sc3(long n, long a, long b, long c)
{
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x8 __asm__("x8") = n;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
	return x0;
}

static ssize_t sys_write(int fd, const void *buf, size_t n) { return sc3(SYS_write, fd, (long)buf, (long)n); }
static ssize_t sys_read(int fd, void *buf, size_t n) { return sc3(SYS_read, fd, (long)buf, (long)n); }
static long sys_close(int fd) { return sc3(SYS_close, fd, 0, 0); }
static long sys_ioctl(int fd, unsigned long req, unsigned long arg) { return sc3(SYS_ioctl, fd, (long)req, (long)arg); }
static long sys_socket(int f, int t, int p) { return sc3(SYS_socket, f, t, p); }
static long sys_bind(int fd, const void *a, unsigned long l) { return sc3(SYS_bind, fd, (long)a, (long)l); }
static long sys_poll(struct pollfd *p, unsigned long n, int timeout_ms) { return sc3(SYS_poll, (long)p, n, timeout_ms); }
static void sleep_ms(long ms)
{
	struct timespec ts;
	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	sc3(SYS_nanosleep, (long)&ts, 0, 0);
}
static void sys_exit(int code) { sc3(SYS_exit, code, 0, 0); for (;;) {} }

static void puts0(const char *s)
{
	size_t n = 0;
	while (s[n]) n++;
	sys_write(1, s, n);
}

static void put_hex_byte(u8 b)
{
	char s[3];
	const char *h = "0123456789abcdef";
	s[0] = h[(b >> 4) & 15];
	s[1] = h[b & 15];
	s[2] = 0;
	puts0(s);
}

static void put_int(long v)
{
	char b[32];
	int i = 0;
	if (v < 0) { puts0("-"); v = -v; }
	if (!v) { puts0("0"); return; }
	while (v && i < 31) { b[i++] = '0' + (v % 10); v /= 10; }
	while (i > 0) { char c[2] = { b[--i], 0 }; puts0(c); }
}

static int parse_int(const char *s)
{
	int v = 0;
	while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
	return v;
}

static void print_addr_le(const u8 *a)
{
	for (int i = 5; i >= 0; i--) {
		put_hex_byte(a[i]);
		if (i) puts0(":");
	}
}

static int send_cmd_wait_event(int ufd, u16 opcode, const u8 *params, u8 plen,
			       u8 *ev_buf, int ev_cap, u8 expect_status_check)
{
	u8 pkt[64];
	int n = 0;
	pkt[n++] = 0x01;
	pkt[n++] = opcode & 0xff;
	pkt[n++] = (opcode >> 8) & 0xff;
	pkt[n++] = plen;
	for (u8 i = 0; i < plen && n < 60; i++) pkt[n++] = params[i];

	ssize_t w = sys_write(ufd, pkt, n);
	puts0("HCI_CMD opcode=0x");
	put_hex_byte(opcode >> 8);
	put_hex_byte(opcode & 0xff);
	puts0(" write_ret=");
	put_int(w);
	puts0("\n");
	if (w != n)
		return -1;

	/* Receive up to 6 packets within 3s, look for Command Complete/Status matching opcode */
	for (int round = 0; round < 6; round++) {
		struct pollfd pfd = { ufd, POLLIN, 0 };
		long pr = sys_poll(&pfd, 1, 1500);
		if (pr <= 0) {
			puts0("HCI_RECV poll timeout/no data\n");
			break;
		}
		u8 buf[512];
		ssize_t r = sys_read(ufd, buf, sizeof(buf));
		if (r <= 0) continue;
		puts0("HCI_RX len=");
		put_int(r);
		puts0(" hex=");
		int dump = r > 32 ? 32 : (int)r;
		for (int i = 0; i < dump; i++) {
			put_hex_byte(buf[i]);
			if (i + 1 < dump) puts0(" ");
		}
		puts0("\n");

		if (r >= 7 && buf[0] == 0x04 && buf[1] == 0x0e) {
			u8 dlen = buf[2];
			u16 ev_op = (u16)(buf[3] | (buf[4] << 8));
			if (ev_op == opcode) {
				u8 status = buf[5];
				puts0("CMD_COMPLETE_MATCH status=0x");
				put_hex_byte(status);
				puts0("\n");
				if (ev_buf && ev_cap > 0) {
					int copy_n = r < ev_cap ? (int)r : ev_cap;
					for (int i = 0; i < copy_n; i++) ev_buf[i] = buf[i];
				}
				(void)dlen;
				return status == 0 ? 0 : -(int)status - 100;
			}
		}
		if (r >= 7 && buf[0] == 0x04 && buf[1] == 0x0f) {
			u16 ev_op = (u16)(buf[4] | (buf[5] << 8));
			if (ev_op == opcode) {
				u8 status = buf[3];
				puts0("CMD_STATUS_MATCH status=0x");
				put_hex_byte(status);
				puts0("\n");
				if (expect_status_check && status == 0)
					return 0;
			}
		}
	}
	puts0("NO_MATCHING_EVENT_FOR_OPCODE\n");
	return -2;
}

void _start_c(long *sp)
{
	long argc = sp[0];
	char **argv = (char **)(sp + 1);
	int dev = (argc > 1) ? parse_int(argv[1]) : 0;

	puts0("BT_HCI_USER_TEST START dev=");
	put_int(dev);
	puts0("\n");

	int ctl = (int)sys_socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
	int ufd = (int)sys_socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
	puts0("sockets ctl=");
	put_int(ctl);
	puts0(" ufd=");
	put_int(ufd);
	puts0("\n");
	if (ctl < 0 || ufd < 0) {
		puts0("SOCKET_FAIL\n");
		sys_exit(1);
	}

	/* Step 1: retry bind on user channel until setup finishes and releases HCI_INIT */
	int bound = 0;
	struct sockaddr_hci haddr;
	haddr.family = AF_BLUETOOTH;
	haddr.dev = (u16)dev;
	haddr.channel = HCI_CHANNEL_USER;
	for (int i = 0; i < 40; i++) {
		long br = sys_bind(ufd, &haddr, sizeof(haddr));
		if (br == 0) {
			puts0("HCI_USER_BIND_OK attempt=");
			put_int(i);
			puts0("\n");
			bound = 1;
			break;
		}
		if (i == 0 || i % 4 == 3) {
			puts0("bind retry i=");
			put_int(i);
			puts0(" ret=");
			put_int(br);
			puts0("\n");
		}
		sleep_ms(500);
	}
	if (!bound) {
		puts0("HCI_USER_BIND_ALL_RETRIES_FAILED\n");
		sys_exit(11);
	}

	/* Step 2: bring device up via raw control socket (triggers btmtk_wmt_open -> WMT BT on) */
	long up_rc = sys_ioctl(ctl, HCIDEVUP, (unsigned long)dev);
	puts0("HCIDEVUP ioctl ret=");
	put_int(up_rc);
	puts0("\n");
	if (up_rc < 0) {
		puts0("HCIDEVUP_FAILED\n");
		sys_close(ufd);
		sys_close(ctl);
		sys_exit(12);
	}
	sleep_ms(500);

	u8 ev[256];
	/* Step 3: Read_BD_ADDR (0x1009) */
	u8 a1[256];
	int rc1 = send_cmd_wait_event(ufd, 0x1009, 0, 0, a1, sizeof(a1), 1);
	if (rc1 == 0 && a1[0] == 0x04 && a1[1] == 0x0e && a1[2] >= 10) {
		puts0("INITIAL_BDADDR=");
		print_addr_le(&a1[6]);
		puts0("\n");
	}

	/* Step 4: Write temp BD_ADDR via MTK vendor opcode 0xFC1A (RAM only) and read back */
	/* Target MAC 22:67:65:00:00:42 stored little-endian on air: {0x42,0x00,0x00,0x65,0x67,0x22} */
	u8 mac_param[6] = { 0x42, 0x00, 0x00, 0x65, 0x67, 0x22 };
	int rc_set = send_cmd_wait_event(ufd, 0xfc1a, mac_param, 6, ev, sizeof(ev), 0);

	u8 a2[256];
	int rc2 = send_cmd_wait_event(ufd, 0x1009, 0, 0, a2, sizeof(a2), 1);
	int mac_match = 0;
	if (rc2 == 0 && a2[0] == 0x04 && a2[1] == 0x0e && a2[2] >= 10) {
		puts0("NEW_BDADDR=");
		print_addr_le(&a2[6]);
		puts0("\n");
		const u8 expected_le[6] = { 0x42, 0x00, 0x00, 0x65, 0x67, 0x22 };
		int eq = 1;
		for (int i = 0; i < 6; i++) if (a2[6 + i] != expected_le[i]) eq = 0;
		mac_match = eq;
		puts0("MAC_WRITE_READBACK_MATCH=");
		puts0(mac_match ? "YES" : "NO");
		puts0("\n");
	}

	/* Step 5: Read_Local_Version_Information (0x1001) */
	send_cmd_wait_event(ufd, 0x1001, 0, 0, ev, sizeof(ev), 1);

	/* Cleanly power BT off via HCIDEVDOWN -> btmtk_wmt_close -> WMT off */
	long dn_rc = sys_ioctl(ctl, HCIDEVDOWN, (unsigned long)dev);
	puts0("HCIDEVDOWN ioctl ret=");
	put_int(dn_rc);
	puts0("\n");
	sys_close(ufd);
	sys_close(ctl);

	if (rc1 == 0 && rc_set == 0 && rc2 == 0 && mac_match) {
		puts0("BT_HCI_FULL_PASS\n");
		sys_exit(0);
	}
	puts0("BT_HCI_PARTIAL_FAIL\n");
	sys_exit(20);
}

__asm__(
	".global _start\n"
	"_start:\n"
	"mov x0, sp\n"
	"bl _start_c\n"
	"b .\n"
);
