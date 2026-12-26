// SPDX-License-Identifier: GPL-2.0
/*
 * Read-only power/ID probe for Redmi 9A (dandelion, MT6765) camera sensors.
 *
 * Bindings (compatible = "t210,cam-power-probe"):
 *   vcama-supply, vcamd-supply, vcamio-supply, vldo28-supply
 *   clocks / clock-names: "mclk0" (CAMTG0/CMMCLK0, GPIO99), "mclk1" (CMMCLK1, GPIO100),
 *                         "mclk2" (CMMCLK2, GPIO108), "mclk3" (CMMCLK3, GPIO88)
 *   reset-gpios: 4 GPIOs in slot order with flag 0 (physical polarity):
 *                [0]=GPIO101 (cam0 RST), [1]=GPIO102 (cam1 RST),
 *                [2]=GPIO109 (cam2 RST/PWDN), [3]=GPIO87 (cam3 RST)
 *   pinctrl (optional, 8 states): "mclk0-on","mclk0-off",...,"mclk3-on","mclk3-off"
 *
 * Safety rules implemented:
 *  - Never powers two candidate slots at once. Between every pass everything is
 *    put into stock power-off state and left to settle for 10 ms.
 *  - Writes to sensors are ONLY I2C register-address pointer bytes inside a
 *    write+repeated-start read transaction (2-byte big-endian pointer for HI1337
 *    and 24xx EEPROM offsets, 1-byte pointer for 8-bit-address sensors). Never
 *    writes sensor page registers (0xfd / 0xfe), OTP enable, stream, or gain/shutter.
 *  - AF 0x0c check uses a 1-byte I2C read (I2C_M_RD, 0 bytes written) for pure ACK.
 *  - LDO voltage is set before enable and checked against regulator constraints by
 *    regulator_set_voltage(); if an LDO is already enabled externally at a wrong
 *    voltage the slot is skipped rather than changing voltage under a live load.
 *  - Every pass uses an applied-step stack undone in reverse order with the exact
 *    stock per-entry delays (delay then power-off), followed by an unconditional
 *    safety sweep. rmmod is clean and idempotent.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/regulator/consumer.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/stdarg.h>
#include <linux/string.h>

#define CAMPROBE_REPORT_SIZE	32768
#define CAMPROBE_MAX_STEPS	16
#define MCLK_FREQ_HZ		24000000UL

enum pwr_rail {
	RAIL_VCAMA = 0,		/* AVDD 2.8V */
	RAIL_VCAMD,		/* DVDD 1.1V / 1.2V */
	RAIL_VCAMIO,		/* DOVDD 1.8V */
	RAIL_VLDO28,		/* AFVDD 2.8V */
	RAIL_NUM,
};

enum step_kind {
	STEP_RAIL = 0,
	STEP_MCLK,
	STEP_RST,
};

struct seq_step {
	u8 kind;
	u8 idx;			/* rail id, mclk index (0..3), or RST index (0..3) */
	bool high;		/* for STEP_RST physical level */
	u32 uv;			/* for STEP_RAIL microvolts */
	u16 delay_ms;		/* stock pin_on_delay */
};

struct applied_step {
	struct seq_step step;
	bool done;		/* action succeeded and needs undo */
};

struct cam_probe_priv {
	struct device *dev;
	struct mutex lock;

	struct regulator *rails[RAIL_NUM];
	bool rail_on[RAIL_NUM];

	struct clk *mclk[4];
	bool mclk_en[4];

	struct gpio_desc *rst[4];	/* flag 0 => physical level */

	struct pinctrl *pctl;
	struct pinctrl_state *mclk_on_st[4];
	struct pinctrl_state *mclk_off_st[4];

	struct i2c_adapter *adap2;	/* 11009000: MAIN + MACRO + AF */
	struct i2c_adapter *adap4;	/* 11011000: SUB + DEPTH */

	struct proc_dir_entry *proc_entry;
	char *report;
	size_t report_len;
	size_t report_cap;
};

static char *probe_slots;
module_param_named(slots, probe_slots, charp, 0444);
MODULE_PARM_DESC(slots, "Optional subset: comma-separated main,sub,macro,depth,af (default all)");

static void report_line(struct cam_probe_priv *priv, const char *fmt, ...)
{
	char line[512];
	va_list args;
	int len;

	va_start(args, fmt);
	len = vsnprintf(line, sizeof(line), fmt, args);
	va_end(args);

	if (len > 0) {
		if (line[len - 1] != '\n' && len < (int)sizeof(line) - 1) {
			line[len++] = '\n';
			line[len] = '\0';
		}
		pr_info("CAMPROBE %s", line);
		if (priv->report && priv->report_len + len < priv->report_cap) {
			memcpy(priv->report + priv->report_len, line, len);
			priv->report_len += len;
			priv->report[priv->report_len] = '\0';
		}
	}
}

static const char *rail_name(int id)
{
	switch (id) {
	case RAIL_VCAMA: return "vcama";
	case RAIL_VCAMD: return "vcamd";
	case RAIL_VCAMIO: return "vcamio";
	case RAIL_VLDO28: return "vldo28";
	default: return "?";
	}
}

static int rail_turn_on(struct cam_probe_priv *priv, int id, u32 uv)
{
	struct regulator *r = priv->rails[id];
	int ret;

	if (!r || IS_ERR(r))
		return -ENODEV;

	if (priv->rail_on[id])
		return 0;

	if (regulator_is_enabled(r)) {
		int cur = regulator_get_voltage(r);

		/*
		 * External user already has this LDO enabled. Never change voltage
		 * under them; only proceed if voltage is already what we need.
		 */
		if (cur > 0 && (cur > (int)uv + 50000 || cur < (int)uv - 50000)) {
			dev_warn(priv->dev, "%s already on at %d uV (wanted %u), skip\n",
				 rail_name(id), cur, uv);
			return -EBUSY;
		}
	} else {
		ret = regulator_set_voltage(r, uv, uv);
		if (ret < 0) {
			dev_warn(priv->dev, "%s set_voltage(%u) failed: %d\n",
				 rail_name(id), uv, ret);
			return ret;
		}
	}

	ret = regulator_enable(r);
	if (ret < 0) {
		dev_warn(priv->dev, "%s enable failed: %d\n", rail_name(id), ret);
		return ret;
	}

	priv->rail_on[id] = true;
	return 0;
}

static void rail_turn_off(struct cam_probe_priv *priv, int id)
{
	if (priv->rail_on[id] && priv->rails[id] && !IS_ERR(priv->rails[id])) {
		int ret = regulator_disable(priv->rails[id]);

		if (ret)
			dev_warn(priv->dev, "%s disable returned %d\n",
				 rail_name(id), ret);
		priv->rail_on[id] = false;
	}
}

static int mclk_turn_on(struct cam_probe_priv *priv, int idx)
{
	struct clk *clk = priv->mclk[idx];
	unsigned long rate;
	int ret;

	if (!clk || IS_ERR(clk))
		return -ENODEV;
	if (priv->mclk_en[idx])
		return 0;

	ret = clk_set_rate(clk, MCLK_FREQ_HZ);
	if (ret) {
		dev_warn(priv->dev, "mclk%d set_rate failed: %d\n", idx, ret);
		return ret;
	}
	rate = clk_get_rate(clk);
	if (rate != MCLK_FREQ_HZ)
		dev_info(priv->dev, "mclk%d rate=%lu Hz (requested 24MHz)\n", idx, rate);

	if (priv->mclk_on_st[idx])
		pinctrl_select_state(priv->pctl, priv->mclk_on_st[idx]);

	ret = clk_prepare_enable(clk);
	if (ret)
		return ret;

	priv->mclk_en[idx] = true;
	return 0;
}

static void mclk_turn_off(struct cam_probe_priv *priv, int idx)
{
	if (!priv->mclk_en[idx])
		return;

	if (priv->mclk_off_st[idx] && priv->pctl)
		pinctrl_select_state(priv->pctl, priv->mclk_off_st[idx]);
	if (priv->mclk[idx] && !IS_ERR(priv->mclk[idx]))
		clk_disable_unprepare(priv->mclk[idx]);
	priv->mclk_en[idx] = false;
}

static void apply_delay_ms(u16 ms)
{
	if (ms)
		usleep_range((u32)ms * 1000, (u32)ms * 1000 + 200);
}

static int step_on(struct cam_probe_priv *priv, const struct seq_step *s)
{
	switch (s->kind) {
	case STEP_RAIL:
		return rail_turn_on(priv, s->idx, s->uv);
	case STEP_MCLK:
		return mclk_turn_on(priv, s->idx);
	case STEP_RST:
		if (!priv->rst[s->idx])
			return -ENODEV;
		return gpiod_set_value_cansleep(priv->rst[s->idx], s->high ? 1 : 0);
	default:
		return -EINVAL;
	}
}

static void step_off_stock(struct cam_probe_priv *priv, const struct seq_step *s)
{
	switch (s->kind) {
	case STEP_RAIL:
		rail_turn_off(priv, s->idx);
		break;
	case STEP_MCLK:
		mclk_turn_off(priv, s->idx);
		break;
	case STEP_RST:
		/* Stock pin_state_off = LEVEL_0 (physical low) for every sensor. */
		if (priv->rst[s->idx])
			gpiod_set_value_cansleep(priv->rst[s->idx], 0);
		break;
	}
}

/* Unconditional safety sweep: all RST low, all MCLK off, all owned LDOs off. */
static void cleanup_all_power(struct cam_probe_priv *priv)
{
	int i;

	for (i = 0; i < 4; i++) {
		if (priv->rst[i])
			gpiod_set_value_cansleep(priv->rst[i], 0);
	}
	for (i = 3; i >= 0; i--)
		mclk_turn_off(priv, i);

	rail_turn_off(priv, RAIL_VLDO28);
	rail_turn_off(priv, RAIL_VCAMD);
	rail_turn_off(priv, RAIL_VCAMIO);
	rail_turn_off(priv, RAIL_VCAMA);
}

/*
 * Execute stock power-on table: set(pin_state_on), mdelay(pin_on_delay), then 5 ms.
 * On completion or failure, undo steps in reverse: mdelay(pin_on_delay) then off.
 * Caller performs the ID reads while rails/clock/RST are still in ON state, then
 * calls seq_power_off() — so seq_begin/seq_power_off are split below.
 */
static int seq_begin(struct cam_probe_priv *priv, const struct seq_step *seq,
		     int nseq, struct applied_step *applied, int *n_applied)
{
	int i, ret;

	*n_applied = 0;
	for (i = 0; i < nseq; i++) {
		ret = step_on(priv, &seq[i]);
		if (ret) {
			report_line(priv, "POWER step %d kind=%u idx=%u FAILED ret=%d (aborting pass)",
				    i, seq[i].kind, seq[i].idx, ret);
			return ret;
		}
		applied[*n_applied].step = seq[i];
		applied[*n_applied].done = true;
		(*n_applied)++;
		apply_delay_ms(seq[i].delay_ms);
	}
	apply_delay_ms(5);	/* stock framework trailing 5 ms */
	apply_delay_ms(5);	/* extra settle margin at 400 kHz bus vs stock 1 MHz */
	return 0;
}

static void seq_power_off(struct cam_probe_priv *priv,
			  const struct applied_step *applied, int n_applied)
{
	int i;

	/* Stock OFF: iterate in reverse, mdelay(pin_on_delay) then set(state_off=0). */
	for (i = n_applied - 1; i >= 0; i--) {
		if (!applied[i].done)
			continue;
		apply_delay_ms(applied[i].step.delay_ms);
		step_off_stock(priv, &applied[i].step);
	}
	cleanup_all_power(priv);
	apply_delay_ms(10);	/* rail discharge / settle before next slot */
}

/* Pure read: 1-byte register address pointer then 1-byte read. No data write. */
static int read_u8_8b_addr(struct i2c_adapter *adap, u8 addr7, u8 reg, u8 *val)
{
	u8 ptr = reg;
	struct i2c_msg msgs[2] = {
		{ .addr = addr7, .flags = 0, .len = 1, .buf = &ptr },
		{ .addr = addr7, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	int ret, i;

	*val = 0;
	for (i = 0; i < 3; i++) {
		ret = i2c_transfer(adap, msgs, 2);
		if (ret == 2)
			return 0;
		if (ret >= 0)
			ret = -EIO;
		msleep(2);
	}
	return ret;
}

/* Pure read: 2-byte big-endian address/offset pointer then 1-byte read. */
static int read_u8_16b_addr(struct i2c_adapter *adap, u8 addr7, u16 reg, u8 *val)
{
	u8 ptr[2] = { (u8)(reg >> 8), (u8)(reg & 0xff) };
	struct i2c_msg msgs[2] = {
		{ .addr = addr7, .flags = 0, .len = 2, .buf = ptr },
		{ .addr = addr7, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	int ret, i;

	*val = 0;
	for (i = 0; i < 3; i++) {
		ret = i2c_transfer(adap, msgs, 2);
		if (ret == 2)
			return 0;
		if (ret >= 0)
			ret = -EIO;
		msleep(2);
	}
	return ret;
}

/* Pure ACK check: 1-byte read with zero preceding write bytes. */
static int ack_read_only(struct i2c_adapter *adap, u8 addr7, u8 *out)
{
	struct i2c_msg msg = {
		.addr = addr7, .flags = I2C_M_RD, .len = 1, .buf = out,
	};
	int ret;

	*out = 0;
	ret = i2c_transfer(adap, &msg, 1);
	if (ret == 1)
		return 0;
	return ret < 0 ? ret : -EIO;
}

static void fmt_read_str(char *buf, size_t size, const char *name, int ret,
			 unsigned int val, int width)
{
	if (ret == 0)
		snprintf(buf, size, "%s=0x%0*x", name, width, val);
	else
		snprintf(buf, size, "%s=ERR(%d)", name, ret);
}

static bool slot_wanted(const char *list, const char *name)
{
	const char *p, *comma;
	size_t nlen = strlen(name), len;

	if (!list || !*list || !strcmp(list, "all"))
		return true;
	for (p = list; *p; p = comma ? comma + 1 : "") {
		comma = strchr(p, ',');
		len = comma ? (size_t)(comma - p) : strlen(p);
		while (len && *p == ' ') {
			p++;
			len--;
		}
		if (len == nlen && !strncmp(p, name, nlen))
			return true;
		if (!comma)
			break;
	}
	return false;
}

static void probe_main(struct cam_probe_priv *priv)
{
	/* HYNIX_HI1337_I / _III sequence (identical for _I and _III in 4.19). */
	static const struct seq_step seq[] = {
		{ STEP_RAIL, RAIL_VCAMIO, false, 1800000, 1 },
		{ STEP_RAIL, RAIL_VCAMA,  false, 2800000, 1 },
		{ STEP_RAIL, RAIL_VCAMD,  false, 1100000, 1 }, /* DVDD 1.1V! */
		{ STEP_MCLK, 0,           false, 0,       5 },
		{ STEP_RST,  0,           true,  0,       1 },
	};
	struct applied_step applied[CAMPROBE_MAX_STEPS];
	int n = 0, r_hi = -ENODEV, r_lo = -ENODEV, re54_1 = -ENODEV, re54_10 = -ENODEV, re58_1 = -ENODEV;
	u8 b_hi = 0, b_lo = 0, e54_1 = 0, e54_10 = 0, e58_1 = 0, af_byte = 0;
	u16 id = 0;
	char s_hi[32], s_lo[32], s_e1[32], s_e2[32], s_e3[32];
	int raf = -ENODEV;

	if (!priv->adap2) {
		report_line(priv, "slot=MAIN SKIP no_i2c2_adapter");
		return;
	}
	if (seq_begin(priv, seq, ARRAY_SIZE(seq), applied, &n)) {
		seq_power_off(priv, applied, n);
		report_line(priv, "slot=MAIN ABORT power_on_failed");
		return;
	}

	/* HI1337 chip ID: 16-bit reg addr 0x0716/0x0717, 1 byte each. */
	r_hi = read_u8_16b_addr(priv->adap2, 0x20, 0x0716, &b_hi);
	r_lo = read_u8_16b_addr(priv->adap2, 0x20, 0x0717, &b_lo);
	if (!r_hi && !r_lo)
		id = ((u16)b_hi << 8) | b_lo;

	/* Pure EEPROM reads (no sensor writes): variant vendor markers = 0x02. */
	re54_1 = read_u8_16b_addr(priv->adap2, 0x54, 0x0001, &e54_1);
	re54_10 = read_u8_16b_addr(priv->adap2, 0x54, 0x0010, &e54_10);
	re58_1 = read_u8_16b_addr(priv->adap2, 0x58, 0x0001, &e58_1);

	fmt_read_str(s_hi, sizeof(s_hi), "reg0716", r_hi, b_hi, 2);
	fmt_read_str(s_lo, sizeof(s_lo), "reg0717", r_lo, b_lo, 2);
	report_line(priv, "slot=MAIN addr=0x20 %s %s raw_id=0x%04x expect=0x1337 match=hi1337 MATCH=%s",
		    s_hi, s_lo, id, (!r_hi && !r_lo && id == 0x1337) ? "yes" : "no");

	fmt_read_str(s_e1, sizeof(s_e1), "ee54_0001", re54_1, e54_1, 2);
	fmt_read_str(s_e2, sizeof(s_e2), "ee54_0010", re54_10, e54_10, 2);
	fmt_read_str(s_e3, sizeof(s_e3), "ee58_0001", re58_1, e58_1, 2);
	report_line(priv, "slot=MAIN eeprom_vendor_raw %s %s %s (0x02=Truly; 0x54=_I/_III eeprom, 0x58=_II eeprom)",
		    s_e1, s_e2, s_e3);

	/* While MAIN is powered, briefly power vldo28 and ACK-check AF 0x0c (pure read). */
	if (priv->rails[RAIL_VLDO28] && !IS_ERR(priv->rails[RAIL_VLDO28])) {
		if (!rail_turn_on(priv, RAIL_VLDO28, 2800000)) {
			apply_delay_ms(5);
			raf = ack_read_only(priv->adap2, 0x0c, &af_byte);
			rail_turn_off(priv, RAIL_VLDO28);
		}
		report_line(priv, "slot=MAIN af=0x0c vldo28_with_main ack=%s (ret=%d)",
			    raf == 0 ? "ACK" : "NACK", raf);
	}

	seq_power_off(priv, applied, n);
}

static void probe_sub(struct cam_probe_priv *priv)
{
	/* GC_GC5035_I / _II / _III sequence (identical in 4.19). */
	static const struct seq_step seq[] = {
		{ STEP_RST,  1, false, 0,       1 }, /* RST low 1ms first */
		{ STEP_RAIL, RAIL_VCAMIO, false, 1800000, 1 },
		{ STEP_RAIL, RAIL_VCAMD,  false, 1200000, 1 }, /* DVDD 1.2V! */
		{ STEP_RAIL, RAIL_VCAMA,  false, 2800000, 1 },
		{ STEP_RST,  1, true,  0,       1 },
		{ STEP_MCLK, 1, false, 0,       1 }, /* MCLK after RST high */
	};
	struct applied_step applied[CAMPROBE_MAX_STEPS];
	int n = 0, rf0 = -ENODEV, rf1 = -ENODEV, re51 = -ENODEV;
	u8 b0 = 0, b1 = 0, e51 = 0;
	u16 id = 0;
	char s0[32], s1[32], se[32];

	if (!priv->adap4) {
		report_line(priv, "slot=SUB SKIP no_i2c4_adapter");
		return;
	}
	if (seq_begin(priv, seq, ARRAY_SIZE(seq), applied, &n)) {
		seq_power_off(priv, applied, n);
		report_line(priv, "slot=SUB ABORT power_on_failed");
		return;
	}

	/* GC5035 ID regs 0xf0/0xf1 (default page 0 after reset; NO 0xfe write). */
	rf0 = read_u8_8b_addr(priv->adap4, 0x3f, 0xf0, &b0);
	rf1 = read_u8_8b_addr(priv->adap4, 0x3f, 0xf1, &b1);
	if (!rf0 && !rf1)
		id = ((u16)b0 << 8) | b1;
	re51 = read_u8_16b_addr(priv->adap4, 0x51, 0x0001, &e51);

	fmt_read_str(s0, sizeof(s0), "regf0", rf0, b0, 2);
	fmt_read_str(s1, sizeof(s1), "regf1", rf1, b1, 2);
	report_line(priv, "slot=SUB addr=0x3f %s %s raw_id=0x%04x expect=0x5035 match=gc5035 MATCH=%s",
		    s0, s1, id, (!rf0 && !rf1 && id == 0x5035) ? "yes" : "no");

	fmt_read_str(se, sizeof(se), "ee51_0001", re51, e51, 2);
	report_line(priv, "slot=SUB eeprom_vendor_raw %s (0x02=Truly)", se);

	seq_power_off(priv, applied, n);
}

static void probe_macro_pass(struct cam_probe_priv *priv, bool is_iii)
{
	/* Two distinct HI259 sequences exist in 4.19 (GPIO109 is PWDN-like). */
	static const struct seq_step seq_i[] = {
		{ STEP_RST,  2, true,  0,       3 },
		{ STEP_RAIL, RAIL_VCAMIO, false, 1800000, 1 },
		{ STEP_RAIL, RAIL_VCAMA,  false, 2800000, 1 },
		{ STEP_MCLK, 2, false, 0,       5 },
		{ STEP_RST,  2, false, 0,       2 },
	};
	static const struct seq_step seq_iii[] = {
		{ STEP_RST,  2, false, 0,       5 },
		{ STEP_RAIL, RAIL_VCAMIO, false, 1800000, 1 },
		{ STEP_RAIL, RAIL_VCAMA,  false, 2800000, 1 },
		{ STEP_MCLK, 2, false, 0,       5 },
		{ STEP_RST,  2, true,  0,       2 },
	};
	struct applied_step applied[CAMPROBE_MAX_STEPS];
	int n = 0, rid = -ENODEV, re1 = -ENODEV, re10 = -ENODEV;
	u8 id8 = 0, ee1 = 0, ee10 = 0;
	char sid[32], se1[32], se10[32];
	const char *tag = is_iii ? "HI259_III" : "HI259_I";

	if (!priv->adap2) {
		report_line(priv, "slot=MACRO SKIP no_i2c2_adapter");
		return;
	}
	if (seq_begin(priv, is_iii ? seq_iii : seq_i,
		      is_iii ? ARRAY_SIZE(seq_iii) : ARRAY_SIZE(seq_i),
		      applied, &n)) {
		seq_power_off(priv, applied, n);
		report_line(priv, "slot=MACRO seq=%s ABORT power_on_failed", tag);
		return;
	}

	/* HI259 raw sensor ID is single byte at reg 0x04; _I expects 0xe1. */
	rid = read_u8_8b_addr(priv->adap2, 0x30, 0x04, &id8);
	/* EEPROM 0x50: offset 0x0001 for _I/_II, 0x0010 for _III. */
	re1 = read_u8_16b_addr(priv->adap2, 0x50, 0x0001, &ee1);
	re10 = read_u8_16b_addr(priv->adap2, 0x50, 0x0010, &ee10);

	fmt_read_str(sid, sizeof(sid), "reg04", rid, id8, 2);
	report_line(priv, "slot=MACRO seq=%s addr=0x30 %s expect_raw=0x00e1 match=hi259 MATCH=%s",
		    tag, sid, (!rid && id8 == 0xe1) ? "yes" : "no");

	fmt_read_str(se1, sizeof(se1), "ee50_0001", re1, ee1, 2);
	fmt_read_str(se10, sizeof(se10), "ee50_0010", re10, ee10, 2);
	report_line(priv, "slot=MACRO seq=%s eeprom_vendor_raw %s %s (0x02=Truly)", tag, se1, se10);

	seq_power_off(priv, applied, n);
}

static void probe_depth_pass(struct cam_probe_priv *priv, bool is_gc02m1)
{
	/* OV02B uses cam3 pinctrl (GPIO87 RST, GPIO88 MCLK) and only AVDD+DOVDD. */
	static const struct seq_step seq_ov[] = {
		{ STEP_RST,  3, false, 0,       5 },
		{ STEP_RAIL, RAIL_VCAMIO, false, 1800000, 1 },
		{ STEP_RAIL, RAIL_VCAMA,  false, 2800000, 1 },
		{ STEP_MCLK, 3, false, 0,       5 },
		{ STEP_RST,  3, true,  0,       2 },
	};
	/* GC02M1 II sequence: RST high before MCLK, also no DVDD. */
	static const struct seq_step seq_gc[] = {
		{ STEP_RST,  3, false, 0,       5 },
		{ STEP_RAIL, RAIL_VCAMIO, false, 1800000, 1 },
		{ STEP_RAIL, RAIL_VCAMA,  false, 2800000, 1 },
		{ STEP_RST,  3, true,  0,       2 },
		{ STEP_MCLK, 3, false, 0,       5 },
	};
	struct applied_step applied[CAMPROBE_MAX_STEPS];
	int n = 0;
	static const u8 gc_addrs[] = { 0x37, 0x10 };
	u8 b2 = 0, b3 = 0, bf0 = 0, bf1 = 0;
	int r2, r3, rf0, rf1;
	u16 ov_id = 0, gc_id = 0;
	char sb2[32], sb3[32], sf0[32], sf1[32];
	int i;
	const char *tag = is_gc02m1 ? "GC02M1_II" : "OV02B_I";

	if (!priv->adap4) {
		report_line(priv, "slot=DEPTH SKIP no_i2c4_adapter");
		return;
	}
	if (seq_begin(priv, is_gc02m1 ? seq_gc : seq_ov,
		      is_gc02m1 ? ARRAY_SIZE(seq_gc) : ARRAY_SIZE(seq_ov),
		      applied, &n)) {
		seq_power_off(priv, applied, n);
		report_line(priv, "slot=DEPTH seq=%s ABORT power_on_failed", tag);
		return;
	}

	/* OV02B at 0x3c: default page 0 regs 0x02/0x03 (NO 0xfd page write, NO OTP writes!). */
	r2 = read_u8_8b_addr(priv->adap4, 0x3c, 0x02, &b2);
	r3 = read_u8_8b_addr(priv->adap4, 0x3c, 0x03, &b3);
	if (!r2 && !r3)
		ov_id = ((u16)b2 << 8) | b3;
	fmt_read_str(sb2, sizeof(sb2), "reg02", r2, b2, 2);
	fmt_read_str(sb3, sizeof(sb3), "reg03", r3, b3, 2);
	report_line(priv, "slot=DEPTH seq=%s addr=0x3c %s %s raw_id=0x%04x expect=0x002b match=ov02b MATCH=%s",
		    tag, sb2, sb3, ov_id, (!r2 && !r3 && ov_id == 0x002b) ? "yes" : "no");

	/* Also read 0x02/0x03 on 0x37 and 0x10 just for raw bus diagnostics? Keep minimal: log 0x3c ACK bytes only above. */

	/* GC02M1 candidate 7-bit addresses 0x37 then 0x10: pure 0xf0/0xf1 read. */
	for (i = 0; i < ARRAY_SIZE(gc_addrs); i++) {
		bf0 = bf1 = 0;
		rf0 = read_u8_8b_addr(priv->adap4, gc_addrs[i], 0xf0, &bf0);
		rf1 = read_u8_8b_addr(priv->adap4, gc_addrs[i], 0xf1, &bf1);
		gc_id = (!rf0 && !rf1) ? ((u16)bf0 << 8) | bf1 : 0;
		fmt_read_str(sf0, sizeof(sf0), "regf0", rf0, bf0, 2);
		fmt_read_str(sf1, sizeof(sf1), "regf1", rf1, bf1, 2);
		report_line(priv, "slot=DEPTH seq=%s addr=0x%02x %s %s raw_id=0x%04x expect=0x02e0 match=gc02m1 MATCH=%s",
			    tag, gc_addrs[i], sf0, sf1, gc_id,
			    (!rf0 && !rf1 && gc_id == 0x02e0) ? "yes" : "no");
	}

	seq_power_off(priv, applied, n);
}

static void probe_af_standalone(struct cam_probe_priv *priv)
{
	static const struct seq_step seq[] = {
		{ STEP_RAIL, RAIL_VLDO28, false, 2800000, 5 },
	};
	struct applied_step applied[CAMPROBE_MAX_STEPS];
	int n = 0, r;
	u8 b = 0;

	if (!priv->adap2 || !priv->rails[RAIL_VLDO28] ||
	    IS_ERR(priv->rails[RAIL_VLDO28])) {
		report_line(priv, "slot=AF SKIP missing_i2c2_or_vldo28");
		return;
	}
	if (seq_begin(priv, seq, ARRAY_SIZE(seq), applied, &n)) {
		seq_power_off(priv, applied, n);
		report_line(priv, "slot=AF ABORT vldo28_on_failed");
		return;
	}
	r = ack_read_only(priv->adap2, 0x0c, &b);
	report_line(priv, "slot=AF addr=0x0c vldo28_only ack=%s first_byte=0x%02x ret=%d",
		    r == 0 ? "ACK" : "NACK", b, r);
	seq_power_off(priv, applied, n);
}

static int cam_probe_run(struct cam_probe_priv *priv)
{
	mutex_lock(&priv->lock);
	priv->report_len = 0;
	if (priv->report)
		priv->report[0] = '\0';

	report_line(priv, "BEGIN read-only camera ID probe (one slot at a time, pointer-only reads)");

	cleanup_all_power(priv);
	apply_delay_ms(10);

	if (slot_wanted(probe_slots, "main"))
		probe_main(priv);
	if (slot_wanted(probe_slots, "sub"))
		probe_sub(priv);
	if (slot_wanted(probe_slots, "macro")) {
		probe_macro_pass(priv, false);
		probe_macro_pass(priv, true);
	}
	if (slot_wanted(probe_slots, "depth")) {
		probe_depth_pass(priv, false);
		probe_depth_pass(priv, true);
	}
	if (slot_wanted(probe_slots, "af"))
		probe_af_standalone(priv);

	cleanup_all_power(priv);
	report_line(priv, "END all camera LDOs/MCLKs off, RST pins low");
	mutex_unlock(&priv->lock);
	return 0;
}

static int cam_probe_proc_show(struct seq_file *m, void *v)
{
	struct cam_probe_priv *priv = m->private;

	seq_printf(m, "%s", priv->report);
	return 0;
}

static int cam_probe_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, cam_probe_proc_show, pde_data(inode));
}

static const struct proc_ops cam_probe_proc_ops = {
	.proc_open	= cam_probe_proc_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static int cam_id_probe_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cam_probe_priv *priv;
	static const char * const rail_con[4] = { "vcama", "vcamd", "vcamio", "vldo28" };
	char pname[16];
	int i, ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->dev = dev;
	mutex_init(&priv->lock);

	priv->report_cap = CAMPROBE_REPORT_SIZE;
	priv->report = devm_kmalloc(dev, priv->report_cap, GFP_KERNEL);
	if (!priv->report) {
		mutex_destroy(&priv->lock);
		return -ENOMEM;
	}
	priv->report[0] = '\0';
	platform_set_drvdata(pdev, priv);

	/* Get all resources non-optionally except vldo28 so missing supply fails safe. */
	for (i = 0; i < RAIL_NUM; i++) {
		if (i == RAIL_VLDO28) {
			struct regulator *r = devm_regulator_get_optional(dev, rail_con[i]);
			if (IS_ERR(r)) {
				if (PTR_ERR(r) == -ENODEV || PTR_ERR(r) == -ENOSYS)
					priv->rails[i] = NULL;
				else
					goto err_res;
			} else {
				priv->rails[i] = r;
			}
		} else {
			struct regulator *r = devm_regulator_get(dev, rail_con[i]);
			if (IS_ERR(r)) {
				ret = PTR_ERR(r);
				mutex_destroy(&priv->lock);
				return dev_err_probe(dev, ret, "failed to get %s regulator\n", rail_con[i]);
			}
			priv->rails[i] = r;
		}
	}

	for (i = 0; i < 4; i++) {
		snprintf(pname, sizeof(pname), "mclk%d", i);
		priv->mclk[i] = devm_clk_get(dev, pname);
		if (IS_ERR(priv->mclk[i])) {
			ret = PTR_ERR(priv->mclk[i]);
			dev_warn(dev, "missing %s clock (%d)\n", pname, ret);
			mutex_destroy(&priv->lock);
			return dev_err_probe(dev, ret, "clock %s required\n", pname);
		}

		priv->rst[i] = devm_gpiod_get_index(dev, "reset", i, GPIOD_OUT_LOW);
		if (IS_ERR(priv->rst[i])) {
			ret = PTR_ERR(priv->rst[i]);
			mutex_destroy(&priv->lock);
			return dev_err_probe(dev, ret, "failed to get reset-gpios[%d]\n", i);
		}
	}

	priv->pctl = devm_pinctrl_get(dev);
	if (IS_ERR(priv->pctl))
		priv->pctl = NULL;
	if (priv->pctl) {
		for (i = 0; i < 4; i++) {
			char onname[24], offname[24];
			struct pinctrl_state *s;

			snprintf(onname, sizeof(onname), "mclk%d-on", i);
			snprintf(offname, sizeof(offname), "mclk%d-off", i);
			s = pinctrl_lookup_state(priv->pctl, onname);
			priv->mclk_on_st[i] = IS_ERR(s) ? NULL : s;
			s = pinctrl_lookup_state(priv->pctl, offname);
			priv->mclk_off_st[i] = IS_ERR(s) ? NULL : s;
		}
	}

	/* Ensure everything starts off before touching any power rail. */
	cleanup_all_power(priv);

	priv->adap2 = i2c_get_adapter(2);
	priv->adap4 = i2c_get_adapter(4);
	if (!priv->adap2 || !priv->adap4)
		dev_warn(dev, "i2c adapter lookup: adap2=%p adap4=%p (missing adapter disables its slots)\n",
			 priv->adap2, priv->adap4);

	priv->proc_entry = proc_create_data("t210_cam_probe", 0444, NULL,
					    &cam_probe_proc_ops, priv);
	if (!priv->proc_entry) {
		if (priv->adap2)
			i2c_put_adapter(priv->adap2);
		if (priv->adap4)
			i2c_put_adapter(priv->adap4);
		mutex_destroy(&priv->lock);
		return -ENOMEM;
	}

	/* Run once synchronously during insmod so user immediately has results. */
	cam_probe_run(priv);
	return 0;

err_res:
	cleanup_all_power(priv);
	mutex_destroy(&priv->lock);
	return dev_err_probe(dev, PTR_ERR(priv->rails[RAIL_VLDO28]),
			     "failed to get vldo28 regulator\n");
}

static void cam_id_probe_remove(struct platform_device *pdev)
{
	struct cam_probe_priv *priv = platform_get_drvdata(pdev);

	mutex_lock(&priv->lock);
	cleanup_all_power(priv);
	mutex_unlock(&priv->lock);

	if (priv->proc_entry)
		proc_remove(priv->proc_entry);
	if (priv->adap2)
		i2c_put_adapter(priv->adap2);
	if (priv->adap4)
		i2c_put_adapter(priv->adap4);
	mutex_destroy(&priv->lock);
}

static const struct of_device_id cam_id_probe_of_match[] = {
	{ .compatible = "t210,cam-power-probe" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, cam_id_probe_of_match);

static struct platform_driver cam_id_probe_driver = {
	.probe = cam_id_probe_probe,
	.remove = cam_id_probe_remove,
	.driver = {
		.name = "cam-id-probe",
		.of_match_table = cam_id_probe_of_match,
	},
};

static int __init cam_id_probe_init(void)
{
	int ret = platform_driver_register(&cam_id_probe_driver);

	if (ret)
		return ret;
	return 0;
}

static void __exit cam_id_probe_exit(void)
{
	platform_driver_unregister(&cam_id_probe_driver);
}

module_init(cam_id_probe_init);
module_exit(cam_id_probe_exit);

MODULE_DESCRIPTION("Redmi 9A (MT6765) read-only camera sensor ID & AF power probe");
MODULE_LICENSE("GPL");
