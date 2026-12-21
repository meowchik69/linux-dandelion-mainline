// SPDX-License-Identifier: GPL-2.0-only
/*
 * Mainline SPI touchscreen driver for Novatek NT36525B / NT36672A / NT36675
 * Based on Xiaomi dandelion-q-oss nt36xxx_spi protocol & memory map.
 */

#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/workqueue.h>

#define NVT_SPI_WRITE_MASK(a)		((a) | 0x80)
#define NVT_SPI_READ_MASK(a)		((a) & 0x7F)
#define NVT_DUMMY_BYTES			1
#define NVT_TRANSFER_LEN		4096
#define NVT_POINT_DATA_LEN		65
#define NVT_MAX_FINGERS			10
#define NVT_ID_BYTE_MAX			6
#define NVT_ENG_RST_ADDR		0x7FFF80

#define NVT_EVENT_MAP_HOST_CMD		0x50
#define NVT_EVENT_MAP_RESET_COMPLETE	0x60
#define NVT_EVENT_MAP_FWINFO		0x78

#define NVT_RESET_STATE_INIT		0xA0
#define NVT_RESET_STATE_MAX		0xAF

#define NVT_FLASH_SECTOR_SIZE		4096
#define NVT_FLASH_END_FLAG_LEN		3

struct nvt_ts_mem_map {
	u32 event_buf_addr;
	u32 boot_rdy_addr;
	u32 por_cd_addr;
	u32 bld_length_addr;
	u32 ilm_length_addr;
	u32 dlm_length_addr;
	u32 bld_des_addr;
	u32 ilm_des_addr;
	u32 dlm_des_addr;
	u32 g_ilm_checksum_addr;
	u32 g_dlm_checksum_addr;
	u32 r_ilm_checksum_addr;
	u32 r_dlm_checksum_addr;
	u32 bld_crc_en_addr;
	u32 dma_crc_en_addr;
};

struct nvt_ts_hw_info {
	u8 carrier_system;
	u8 hw_crc;
};

struct nvt_ts_trim_id {
	u8 id[NVT_ID_BYTE_MAX];
	u8 mask[NVT_ID_BYTE_MAX];
	const struct nvt_ts_mem_map *mmap;
	const struct nvt_ts_hw_info *hwinfo;
};

struct nvt_ts_bin_map {
	char name[16];
	u32 bin_addr;
	u32 sram_addr;
	u32 size;
	u32 crc;
};

static const struct nvt_ts_mem_map nt36675_mmap = {
	.event_buf_addr      = 0x22D00,
	.boot_rdy_addr       = 0x3F10D,
	.bld_length_addr     = 0x3F138,
	.ilm_length_addr     = 0x3F118,
	.dlm_length_addr     = 0x3F130,
	.bld_des_addr        = 0x3F114,
	.ilm_des_addr        = 0x3F128,
	.dlm_des_addr        = 0x3F12C,
	.g_ilm_checksum_addr = 0x3F100,
	.g_dlm_checksum_addr = 0x3F104,
	.r_ilm_checksum_addr = 0x3F120,
	.r_dlm_checksum_addr = 0x3F124,
	.bld_crc_en_addr     = 0x3F30E,
	.dma_crc_en_addr     = 0x3F136,
};

static const struct nvt_ts_mem_map nt36672a_mmap = {
	.event_buf_addr      = 0x21C00,
	.boot_rdy_addr       = 0x3F10D,
	.bld_length_addr     = 0x3F10E,
	.ilm_length_addr     = 0x3F118,
	.dlm_length_addr     = 0x3F130,
	.bld_des_addr        = 0x3F114,
	.ilm_des_addr        = 0x3F128,
	.dlm_des_addr        = 0x3F12C,
	.g_ilm_checksum_addr = 0x3F100,
	.g_dlm_checksum_addr = 0x3F104,
	.r_ilm_checksum_addr = 0x3F120,
	.r_dlm_checksum_addr = 0x3F124,
	.bld_crc_en_addr     = 0x3F30E,
	.dma_crc_en_addr     = 0x3F132,
};

static const struct nvt_ts_mem_map nt36525_mmap = {
	.event_buf_addr      = 0x11A00,
	.boot_rdy_addr       = 0x1F141,
	.por_cd_addr         = 0x1F61C,
	.r_ilm_checksum_addr = 0x1BF00,
};

static const struct nvt_ts_hw_info nt36675_hw  = { .carrier_system = 2, .hw_crc = 2 };
static const struct nvt_ts_hw_info nt36672a_hw = { .carrier_system = 0, .hw_crc = 1 };
static const struct nvt_ts_hw_info nt36525_hw  = { .carrier_system = 0, .hw_crc = 0 };

static const struct nvt_ts_trim_id trim_id_table[] = {
	{ {0xFF, 0xFF, 0xFF, 0x75, 0x66, 0x03}, {0, 0, 0, 1, 1, 1}, &nt36675_mmap,  &nt36675_hw  },
	{ {0x0B, 0xFF, 0xFF, 0x25, 0x65, 0x03}, {1, 0, 0, 1, 1, 1}, &nt36672a_mmap, &nt36672a_hw },
	{ {0x0B, 0xFF, 0xFF, 0x72, 0x66, 0x03}, {1, 0, 0, 1, 1, 1}, &nt36672a_mmap, &nt36672a_hw },
	{ {0x0B, 0xFF, 0xFF, 0x82, 0x66, 0x03}, {1, 0, 0, 1, 1, 1}, &nt36672a_mmap, &nt36672a_hw },
	{ {0x0A, 0xFF, 0xFF, 0x72, 0x65, 0x03}, {1, 0, 0, 1, 1, 1}, &nt36672a_mmap, &nt36672a_hw },
	{ {0x0A, 0xFF, 0xFF, 0x72, 0x66, 0x03}, {1, 0, 0, 1, 1, 1}, &nt36672a_mmap, &nt36672a_hw },
	{ {0xFF, 0xFF, 0xFF, 0x25, 0x65, 0x03}, {0, 0, 0, 1, 1, 1}, &nt36525_mmap,  &nt36525_hw  },
};

struct nvt_spi_ts {
	struct spi_device *spi;
	struct input_dev *input;
	struct touchscreen_properties prop;
	struct delayed_work fw_work;
	struct mutex lock;
	struct mutex spi_lock;
	const struct nvt_ts_mem_map *mmap;
	u8 hw_crc;
	u32 swrst_n8_addr;
	u32 spi_rd_fast_addr;
	const char *fw_name;
	u32 max_x;
	u32 max_y;
	u8 *tx_buf;
	u8 *rx_buf;
	u8 *fw_buf;
	int fw_retries;
	bool ready;
	u8 wdt_cnt;
};

static u32 nvt_le32(const u8 *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
}

static u32 nvt_sw_checksum(const u8 *data, size_t len)
{
	u32 sum = 0;
	size_t i;

	for (i = 0; i < len + 1; i++)
		sum += data[i];
	sum += len;
	return (~sum) + 1;
}

static int nvt_spi_read(struct nvt_spi_ts *ts, u8 *buf, size_t len)
{
	struct spi_transfer t = {
		.tx_buf = ts->tx_buf,
		.rx_buf = ts->rx_buf,
		.len = len + NVT_DUMMY_BYTES,
	};
	struct spi_message m;
	int ret, retries;

	if (len + NVT_DUMMY_BYTES > NVT_TRANSFER_LEN + 8)
		return -EINVAL;

	mutex_lock(&ts->spi_lock);
	buf[0] = NVT_SPI_READ_MASK(buf[0]);
	memcpy(ts->tx_buf, buf, len);
	ts->tx_buf[len] = 0;

	for (retries = 0; retries < 5; retries++) {
		spi_message_init(&m);
		spi_message_add_tail(&t, &m);
		ret = spi_sync(ts->spi, &m);
		if (ret == 0)
			break;
	}
	if (ret == 0 && len > 1)
		memcpy(buf + 1, ts->rx_buf + 2, len - 1);
	mutex_unlock(&ts->spi_lock);

	return ret;
}

static int nvt_spi_write(struct nvt_spi_ts *ts, u8 *buf, size_t len)
{
	struct spi_transfer t = {
		.tx_buf = ts->tx_buf,
		.len = len,
	};
	struct spi_message m;
	int ret, retries;

	if (len > NVT_TRANSFER_LEN + 8)
		return -EINVAL;

	mutex_lock(&ts->spi_lock);
	buf[0] = NVT_SPI_WRITE_MASK(buf[0]);
	memcpy(ts->tx_buf, buf, len);

	for (retries = 0; retries < 5; retries++) {
		spi_message_init(&m);
		spi_message_add_tail(&t, &m);
		ret = spi_sync(ts->spi, &m);
		if (ret == 0)
			break;
	}
	mutex_unlock(&ts->spi_lock);

	return ret;
}

static int nvt_set_page(struct nvt_spi_ts *ts, u32 addr)
{
	u8 buf[3] = { 0xFF, (addr >> 15) & 0xFF, (addr >> 7) & 0xFF };

	return nvt_spi_write(ts, buf, sizeof(buf));
}

static int nvt_write_addr(struct nvt_spi_ts *ts, u32 addr, u8 val)
{
	u8 buf[2];
	int ret;

	ret = nvt_set_page(ts, addr);
	if (ret)
		return ret;

	buf[0] = addr & 0x7F;
	buf[1] = val;
	return nvt_spi_write(ts, buf, sizeof(buf));
}

static void nvt_bootloader_reset(struct nvt_spi_ts *ts)
{
	nvt_write_addr(ts, ts->swrst_n8_addr, 0x69);
	mdelay(5);
	if (ts->spi_rd_fast_addr)
		nvt_write_addr(ts, ts->spi_rd_fast_addr, 0x00);
}

static void nvt_eng_reset(struct nvt_spi_ts *ts)
{
	nvt_write_addr(ts, NVT_ENG_RST_ADDR, 0x5A);
	mdelay(1);
}

static void nvt_bld_crc_enable(struct nvt_spi_ts *ts)
{
	u8 buf[2];

	nvt_set_page(ts, ts->mmap->bld_crc_en_addr);
	buf[0] = ts->mmap->bld_crc_en_addr & 0x7F;
	buf[1] = 0xFF;
	nvt_spi_read(ts, buf, 2);

	buf[0] = ts->mmap->bld_crc_en_addr & 0x7F;
	buf[1] |= BIT(7);
	nvt_spi_write(ts, buf, 2);
}

static void nvt_fw_crc_enable(struct nvt_spi_ts *ts)
{
	u8 buf[2];

	nvt_set_page(ts, ts->mmap->event_buf_addr);
	buf[0] = NVT_EVENT_MAP_RESET_COMPLETE & 0x7F;
	buf[1] = 0x00;
	nvt_spi_write(ts, buf, 2);

	buf[0] = NVT_EVENT_MAP_HOST_CMD & 0x7F;
	buf[1] = 0xAE;
	nvt_spi_write(ts, buf, 2);
}

static void nvt_boot_ready(struct nvt_spi_ts *ts)
{
	nvt_write_addr(ts, ts->mmap->boot_rdy_addr, 1);
	mdelay(5);
	if (!ts->hw_crc) {
		nvt_write_addr(ts, ts->mmap->boot_rdy_addr, 0);
		nvt_write_addr(ts, ts->mmap->por_cd_addr, 0xA0);
	}
}

static int nvt_check_fw_reset_state(struct nvt_spi_ts *ts, u8 state)
{
	u8 buf[6];
	int retry;

	nvt_set_page(ts, ts->mmap->event_buf_addr | NVT_EVENT_MAP_RESET_COMPLETE);
	for (retry = 0; retry <= 25; retry++) {
		memset(buf, 0, sizeof(buf));
		buf[0] = NVT_EVENT_MAP_RESET_COMPLETE;
		nvt_spi_read(ts, buf, sizeof(buf));
		if (buf[1] >= state && buf[1] <= NVT_RESET_STATE_MAX)
			return 0;
		usleep_range(10000, 12000);
	}

	dev_err(&ts->spi->dev, "FW reset state timeout: %*ph\n", 5, buf + 1);
	return -ETIMEDOUT;
}

static int nvt_check_chip_ver_trim(struct nvt_spi_ts *ts)
{
	u8 buf[7];
	int retry, list, i;

	for (retry = 0; retry < 5; retry++) {
		nvt_bootloader_reset(ts);
		nvt_set_page(ts, 0x1F64E);

		memset(buf, 0, sizeof(buf));
		buf[0] = 0x4E;
		nvt_spi_read(ts, buf, sizeof(buf));
		dev_info(&ts->spi->dev, "Chip trim ID: %*ph\n", 6, buf + 1);

		for (list = 0; list < ARRAY_SIZE(trim_id_table); list++) {
			for (i = 0; i < NVT_ID_BYTE_MAX; i++) {
				if (trim_id_table[list].mask[i] &&
				    buf[i + 1] != trim_id_table[list].id[i])
					break;
			}
			if (i == NVT_ID_BYTE_MAX) {
				ts->mmap = trim_id_table[list].mmap;
				ts->hw_crc = trim_id_table[list].hwinfo->hw_crc;
				dev_info(&ts->spi->dev,
					 "Matched Novatek IC (idx=%d, hw_crc=%u, event_buf=0x%x)\n",
					 list, ts->hw_crc, ts->mmap->event_buf_addr);
				return 0;
			}
		}
		msleep(10);
	}

	return -ENODEV;
}

static int nvt_write_sram(struct nvt_spi_ts *ts, const u8 *fwdata,
			  u32 sram_addr, u32 size, u32 bin_addr)
{
	u32 remain = size;
	int ret;

	while (remain > 0) {
		u32 chunk = min_t(u32, remain, NVT_TRANSFER_LEN);

		ret = nvt_set_page(ts, sram_addr);
		if (ret)
			return ret;

		ts->fw_buf[0] = sram_addr & 0x7F;
		memcpy(ts->fw_buf + 1, fwdata + bin_addr, chunk);
		ret = nvt_spi_write(ts, ts->fw_buf, chunk + 1);
		if (ret)
			return ret;

		sram_addr += chunk;
		bin_addr += chunk;
		remain -= chunk;
	}

	return 0;
}

static void nvt_set_bld_crc_bank(struct nvt_spi_ts *ts, u32 des_addr, u32 sram_addr,
				 u32 len_addr, u32 size, u32 crc_addr, u32 crc)
{
	u8 buf[5];

	nvt_set_page(ts, des_addr);
	buf[0] = des_addr & 0x7F;
	buf[1] = sram_addr & 0xFF;
	buf[2] = (sram_addr >> 8) & 0xFF;
	buf[3] = (sram_addr >> 16) & 0xFF;
	nvt_spi_write(ts, buf, 4);

	buf[0] = len_addr & 0x7F;
	buf[1] = size & 0xFF;
	buf[2] = (size >> 8) & 0xFF;
	buf[3] = (size >> 16) & 0x01;
	nvt_spi_write(ts, buf, ts->hw_crc > 1 ? 4 : 3);

	buf[0] = crc_addr & 0x7F;
	buf[1] = crc & 0xFF;
	buf[2] = (crc >> 8) & 0xFF;
	buf[3] = (crc >> 16) & 0xFF;
	buf[4] = (crc >> 24) & 0xFF;
	nvt_spi_write(ts, buf, 5);
}

static int nvt_download_firmware(struct nvt_spi_ts *ts, const struct firmware *fw)
{
	struct nvt_ts_bin_map *bmap = NULL;
	const u8 *d = fw->data;
	size_t fwsize = fw->size;
	size_t need_size = 0;
	u32 end, pos, part_cnt, list;
	u8 info_sec_num = 0, ovly_sec_num = 0, ovly_info;
	int i, retry, ret = 0;

	/* Locate NVT/MOD sector end marker */
	for (i = fwsize / NVT_FLASH_SECTOR_SIZE; i > 0; i--) {
		const u8 *tag = d + i * NVT_FLASH_SECTOR_SIZE - NVT_FLASH_END_FLAG_LEN;

		if (!memcmp(tag, "NVT", 3) || !memcmp(tag, "MOD", 3)) {
			need_size = i * NVT_FLASH_SECTOR_SIZE;
			break;
		}
	}
	if (!need_size) {
		dev_err(&ts->spi->dev, "NVT/MOD end marker not found in firmware\n");
		return -EINVAL;
	}

	end = nvt_le32(d);
	pos = 0x30;
	while (pos < end) {
		info_sec_num++;
		pos += 0x10;
	}

	ovly_info = (d[0x28] & 0x10) >> 4;
	ovly_sec_num = ovly_info ? (d[0x28] & 0x0F) : 0;
	part_cnt = 2 + ovly_sec_num + info_sec_num;

	bmap = kcalloc(part_cnt, sizeof(*bmap), GFP_KERNEL);
	if (!bmap)
		return -ENOMEM;

	for (list = 0; list < part_cnt; list++) {
		if (list < 2) {
			bmap[list].bin_addr  = nvt_le32(&d[0 + list * 12]);
			bmap[list].sram_addr = nvt_le32(&d[4 + list * 12]);
			bmap[list].size      = nvt_le32(&d[8 + list * 12]);
			bmap[list].crc = ts->hw_crc ?
				nvt_le32(&d[0x18 + list * 4]) :
				nvt_sw_checksum(&d[bmap[list].bin_addr], bmap[list].size);
		} else if (list < 2 + info_sec_num) {
			pos = 0x30 + 0x10 * (list - 2);
			bmap[list].sram_addr = nvt_le32(&d[pos]);
			bmap[list].size      = nvt_le32(&d[pos + 4]);
			bmap[list].bin_addr  = nvt_le32(&d[pos + 8]);
			bmap[list].crc = ts->hw_crc ?
				nvt_le32(&d[pos + 12]) :
				nvt_sw_checksum(&d[bmap[list].bin_addr], bmap[list].size);
		} else {
			pos = bmap[1].bin_addr + 0x10 * (list - 2 - info_sec_num);
			bmap[list].sram_addr = nvt_le32(&d[pos]);
			bmap[list].size      = nvt_le32(&d[pos + 4]);
			bmap[list].bin_addr  = nvt_le32(&d[pos + 8]);
			bmap[list].crc = ts->hw_crc ?
				nvt_le32(&d[pos + 12]) :
				nvt_sw_checksum(&d[bmap[list].bin_addr], bmap[list].size);
		}

		if (bmap[list].bin_addr + bmap[list].size > fwsize) {
			dev_err(&ts->spi->dev, "Partition %u out of bounds\n", list);
			ret = -EINVAL;
			goto out;
		}
	}

	for (retry = 0; retry < 3; retry++) {
		if (!ts->hw_crc)
			nvt_eng_reset(ts);
		nvt_bootloader_reset(ts);
		if (!ts->hw_crc)
			nvt_write_addr(ts, ts->mmap->event_buf_addr | NVT_EVENT_MAP_RESET_COMPLETE, 0x00);

		for (list = 0; list < part_cnt; list++) {
			if (!bmap[list].size)
				continue;
			ret = nvt_write_sram(ts, d, bmap[list].sram_addr,
					     bmap[list].size + 1, bmap[list].bin_addr);
			if (ret)
				break;
		}
		if (ret)
			continue;

		if (ts->hw_crc) {
			nvt_set_bld_crc_bank(ts, ts->mmap->ilm_des_addr, bmap[0].sram_addr,
					     ts->mmap->ilm_length_addr, bmap[0].size,
					     ts->mmap->g_ilm_checksum_addr, bmap[0].crc);
			nvt_set_bld_crc_bank(ts, ts->mmap->dlm_des_addr, bmap[1].sram_addr,
					     ts->mmap->dlm_length_addr, bmap[1].size,
					     ts->mmap->g_dlm_checksum_addr, bmap[1].crc);
			nvt_bld_crc_enable(ts);
			nvt_fw_crc_enable(ts);
		}

		nvt_boot_ready(ts);
		ret = nvt_check_fw_reset_state(ts, NVT_RESET_STATE_INIT);
		if (!ret)
			break;
	}

	if (!ret) {
		u8 fwinfo[18] = { 0 };

		nvt_set_page(ts, ts->mmap->event_buf_addr | NVT_EVENT_MAP_FWINFO);
		fwinfo[0] = NVT_EVENT_MAP_FWINFO;
		nvt_spi_read(ts, fwinfo, 17);
		dev_info(&ts->spi->dev,
			 "Firmware loaded! fw_ver=0x%02x x_max=%u y_max=%u\n",
			 fwinfo[1],
			 (fwinfo[5] << 8) | fwinfo[6],
			 (fwinfo[7] << 8) | fwinfo[8]);
		/* Leave xdata page pointing at EVENT_BUF_ADDR for IRQ reads */
		nvt_set_page(ts, ts->mmap->event_buf_addr);
	}

out:
	kfree(bmap);
	return ret;
}

static irqreturn_t nvt_ts_irq_handler(int irq, void *dev_id)
{
	struct nvt_spi_ts *ts = dev_id;
	u8 point_data[NVT_POINT_DATA_LEN + 2] = { 0 };
	u8 pressed[NVT_MAX_FINGERS] = { 0 };
	int i, finger_cnt = 0;
	int ret;

	if (!ts->ready)
		return IRQ_HANDLED;

	mutex_lock(&ts->lock);

	point_data[0] = 0x00;
	ret = nvt_spi_read(ts, point_data, NVT_POINT_DATA_LEN + 1);
	if (ret < 0)
		goto out;

	/* WDT / ESD recovery check */
	for (i = 1; i < 7; i++) {
		if (point_data[i] != 0xFD && point_data[i] != 0xFE) {
			ts->wdt_cnt = 0;
			break;
		}
	}
	if (i == 7) {
		if (++ts->wdt_cnt > 5) {
			ts->wdt_cnt = 0;
			dev_warn(&ts->spi->dev, "WDT reset detected, reloading firmware\n");
			schedule_delayed_work(&ts->fw_work, 0);
		}
		goto out;
	}

	for (i = 0; i < NVT_MAX_FINGERS; i++) {
		u32 pos = 1 + 6 * i;
		u8 id = point_data[pos] >> 3;
		u8 state = point_data[pos] & 0x07;
		u32 x, y, w, p;

		if (id == 0 || id > NVT_MAX_FINGERS)
			continue;

		if (state == 0x01 || state == 0x02) {
			x = ((u32)point_data[pos + 1] << 4) | (point_data[pos + 3] >> 4);
			y = ((u32)point_data[pos + 2] << 4) | (point_data[pos + 3] & 0x0F);
			if (x > ts->max_x || y > ts->max_y)
				continue;

			w = point_data[pos + 4] ? point_data[pos + 4] : 1;
			if (i < 2)
				p = min_t(u32, point_data[pos + 5] + (point_data[i + 63] << 8), 1000);
			else
				p = point_data[pos + 5];
			if (!p)
				p = 1;

			pressed[id - 1] = 1;
			input_mt_slot(ts->input, id - 1);
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
			touchscreen_report_pos(ts->input, &ts->prop, x, y, true);
			input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, w);
			input_report_abs(ts->input, ABS_MT_PRESSURE, p);
			finger_cnt++;
		}
	}

	for (i = 0; i < NVT_MAX_FINGERS; i++) {
		if (!pressed[i]) {
			input_mt_slot(ts->input, i);
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);

out:
	mutex_unlock(&ts->lock);
	return IRQ_HANDLED;
}

static struct nvt_spi_ts *g_nvt_ts;

void nvt_ts_panel_unprepared(void)
{
	struct nvt_spi_ts *ts = READ_ONCE(g_nvt_ts);

	if (!ts)
		return;
	ts->ready = false;
	cancel_delayed_work(&ts->fw_work);
}
EXPORT_SYMBOL_GPL(nvt_ts_panel_unprepared);

void nvt_ts_panel_prepared(void)
{
	struct nvt_spi_ts *ts = READ_ONCE(g_nvt_ts);

	if (!ts)
		return;
	ts->fw_retries = 0;
	ts->wdt_cnt = 0;
	mod_delayed_work(system_wq, &ts->fw_work, msecs_to_jiffies(20));
}
EXPORT_SYMBOL_GPL(nvt_ts_panel_prepared);

static void nvt_fw_work_fn(struct work_struct *work)
{
	struct nvt_spi_ts *ts = container_of(work, struct nvt_spi_ts, fw_work.work);
	const struct firmware *fw = NULL;
	int ret;

	ret = firmware_request_nowarn(&fw, ts->fw_name, &ts->spi->dev);
	if (ret) {
		if (++ts->fw_retries <= 30) {
			schedule_delayed_work(&ts->fw_work, msecs_to_jiffies(2000));
		} else {
			dev_err(&ts->spi->dev, "Failed to load %s after retries (%d)\n",
				ts->fw_name, ret);
		}
		return;
	}

	mutex_lock(&ts->lock);
	ts->ready = false;
	ret = nvt_download_firmware(ts, fw);
	if (!ret)
		ts->ready = true;
	mutex_unlock(&ts->lock);

	release_firmware(fw);
}

static int nvt_spi_ts_probe(struct spi_device *spi)
{
	struct nvt_spi_ts *ts;
	struct input_dev *input;
	int ret;

	ts = devm_kzalloc(&spi->dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->spi = spi;
	spi_set_drvdata(spi, ts);
	mutex_init(&ts->lock);
	mutex_init(&ts->spi_lock);

	ts->tx_buf = devm_kzalloc(&spi->dev, NVT_TRANSFER_LEN + 8, GFP_KERNEL);
	ts->rx_buf = devm_kzalloc(&spi->dev, NVT_TRANSFER_LEN + 8, GFP_KERNEL);
	ts->fw_buf = devm_kzalloc(&spi->dev, NVT_TRANSFER_LEN + 8, GFP_KERNEL);
	if (!ts->tx_buf || !ts->rx_buf || !ts->fw_buf)
		return -ENOMEM;

	spi->mode = SPI_MODE_3;
	spi->bits_per_word = 8;
	ret = spi_setup(spi);
	if (ret)
		return ret;

	if (of_property_read_u32(spi->dev.of_node, "novatek,swrst-n8-addr", &ts->swrst_n8_addr))
		ts->swrst_n8_addr = 0x3F0FE;
	if (of_property_read_u32(spi->dev.of_node, "novatek,spi-rd-fast-addr", &ts->spi_rd_fast_addr))
		ts->spi_rd_fast_addr = 0x3F310;
	if (of_property_read_string(spi->dev.of_node, "firmware-name", &ts->fw_name))
		ts->fw_name = "novatek_ts_djn_fw.bin";
	if (of_property_read_u32(spi->dev.of_node, "touchscreen-size-x", &ts->max_x))
		ts->max_x = 720;
	if (of_property_read_u32(spi->dev.of_node, "touchscreen-size-y", &ts->max_y))
		ts->max_y = 1600;

	nvt_eng_reset(ts);
	msleep(10);

	ret = nvt_check_chip_ver_trim(ts);
	if (ret) {
		dev_err(&spi->dev, "Novatek SPI touch IC not detected (%d)\n", ret);
		return ret;
	}

	input = devm_input_allocate_device(&spi->dev);
	if (!input)
		return -ENOMEM;

	ts->input = input;
	input->name = "Novatek NT36525B Touchscreen";
	input->id.bustype = BUS_SPI;
	input->dev.parent = &spi->dev;

	input_set_abs_params(input, ABS_MT_POSITION_X, 0, ts->max_x - 1, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, ts->max_y - 1, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(input, ABS_MT_PRESSURE, 0, 1000, 0, 0);
	touchscreen_parse_properties(input, true, &ts->prop);

	ret = input_mt_init_slots(input, NVT_MAX_FINGERS,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return ret;

	ret = input_register_device(input);
	if (ret)
		return ret;

	INIT_DELAYED_WORK(&ts->fw_work, nvt_fw_work_fn);

	ret = devm_request_threaded_irq(&spi->dev, spi->irq, NULL,
					nvt_ts_irq_handler,
					IRQF_TRIGGER_RISING | IRQF_ONESHOT,
					dev_name(&spi->dev), ts);
	if (ret) {
		dev_err(&spi->dev, "Failed to request IRQ %d (%d)\n", spi->irq, ret);
		return ret;
	}

	WRITE_ONCE(g_nvt_ts, ts);

	/* Trigger async firmware load (and re-triggered on every TDDI panel reset) */
	schedule_delayed_work(&ts->fw_work, msecs_to_jiffies(200));

	return 0;
}

static void nvt_spi_ts_remove(struct spi_device *spi)
{
	struct nvt_spi_ts *ts = spi_get_drvdata(spi);

	WRITE_ONCE(g_nvt_ts, NULL);
	cancel_delayed_work_sync(&ts->fw_work);
}

static const struct spi_device_id nvt_spi_ts_id[] = {
	{ "nt36525b-spi", 0 },
	{ "NVT-ts-spi", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, nvt_spi_ts_id);

static const struct of_device_id nvt_spi_ts_of_match[] = {
	{ .compatible = "novatek,nt36525b-spi" },
	{ .compatible = "novatek,NVT-ts-spi" },
	{ }
};
MODULE_DEVICE_TABLE(of, nvt_spi_ts_of_match);

static struct spi_driver nvt_spi_ts_driver = {
	.driver = {
		.name = "novatek-nt36525-spi",
		.of_match_table = nvt_spi_ts_of_match,
	},
	.id_table = nvt_spi_ts_id,
	.probe = nvt_spi_ts_probe,
	.remove = nvt_spi_ts_remove,
};
module_spi_driver(nvt_spi_ts_driver);

MODULE_DESCRIPTION("Novatek NT36525B/NT36xxx SPI Touchscreen Driver");
MODULE_LICENSE("GPL");
