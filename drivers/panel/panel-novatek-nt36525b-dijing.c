// SPDX-License-Identifier: GPL-2.0-only
/*
 * Novatek NT36525B BOE/Dijing 720x1600 MIPI DSI video-mode panel driver
 * for Xiaomi Redmi 9A (dandelion, MT6762G/MT6765).
 *
 * Init sequence and timings derived from Xiaomi dandelion-q-oss
 * nt36525b_vdo_hdp_boe_dijing.c.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

struct nt36525b_dijing {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *reset_gpio;
	bool from_lk;
};

/* Weak hooks into Novatek SPI TDDI touch driver to reload SRAM firmware across panel resets */
extern void __weak nvt_ts_panel_unprepared(void);
extern void __weak nvt_ts_panel_prepared(void);

static bool lk_handoff;
module_param(lk_handoff, bool, 0444);
MODULE_PARM_DESC(lk_handoff, "Take over the panel LK initialised instead of resetting it");

static inline struct nt36525b_dijing *to_nt36525b_dijing(struct drm_panel *panel)
{
	return container_of(panel, struct nt36525b_dijing, panel);
}

static int nt36525b_dijing_prepare(struct drm_panel *panel)
{
	struct nt36525b_dijing *ctx = to_nt36525b_dijing(panel);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };
	u8 mode = 0;
	int ret;

	if (ctx->from_lk) {
		ctx->from_lk = false;
		ret = gpiod_direction_output(ctx->reset_gpio, 0);
		if (ret)
			return ret;

		ret = mipi_dsi_dcs_get_power_mode(ctx->dsi, &mode);
		if (!ret && (mode & (BIT(4) | BIT(2))) == (BIT(4) | BIT(2))) {
			dev_info(&ctx->dsi->dev, "LK handoff verified (power mode 0x%02x)\n", mode);
			return 0;
		}
		dev_info(&ctx->dsi->dev, "LK handoff check failed (ret=%d mode=0x%02x), resetting\n",
			 ret, mode);
	}

	/* Reset pulse per Xiaomi nt36525b_vdo_hdp_boe_dijing.c (active-low GPIO45) */
	ret = gpiod_direction_output(ctx->reset_gpio, 0);
	if (ret)
		return ret;
	msleep(5);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	msleep(10);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	msleep(20);

	/* Page 0x23: 11-bit PWM at 30 kHz */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x23);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0x00);

	/* Page 0x10: standard user commands */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	/* Non-zero initial brightness (~72%) so panel lights immediately */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x05, 0xc2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x2c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x68, 0x02, 0x01);

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	if (dsi_ctx.accum_err) {
		dev_err(&ctx->dsi->dev, "Panel init sequence failed: %d\n", dsi_ctx.accum_err);
		gpiod_set_value_cansleep(ctx->reset_gpio, 1);
		return dsi_ctx.accum_err;
	}

	if (nvt_ts_panel_prepared)
		nvt_ts_panel_prepared();

	return 0;
}

static int nt36525b_dijing_unprepare(struct drm_panel *panel)
{
	struct nt36525b_dijing *ctx = to_nt36525b_dijing(panel);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	if (nvt_ts_panel_unprepared)
		nvt_ts_panel_unprepared();

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);
	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 145);

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	msleep(20);

	return 0;
}

static const struct drm_display_mode nt36525b_dijing_mode = {
	.clock = 86897, /* 894 * 1620 * 60 Hz */
	.hdisplay = 720,
	.hsync_start = 720 + 85,
	.hsync_end = 720 + 85 + 4,
	.htotal = 720 + 85 + 4 + 85,
	.vdisplay = 1600,
	.vsync_start = 1600 + 10,
	.vsync_end = 1600 + 10 + 2,
	.vtotal = 1600 + 10 + 2 + 8,
	.width_mm = 68,
	.height_mm = 151,
};

static int nt36525b_dijing_get_modes(struct drm_panel *panel,
				     struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &nt36525b_dijing_mode);
	if (!mode)
		return -ENOMEM;

	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = nt36525b_dijing_mode.width_mm;
	connector->display_info.height_mm = nt36525b_dijing_mode.height_mm;
	connector->display_info.bpc = 8;

	return 1;
}

static const struct drm_panel_funcs nt36525b_dijing_panel_funcs = {
	.prepare = nt36525b_dijing_prepare,
	.unprepare = nt36525b_dijing_unprepare,
	.get_modes = nt36525b_dijing_get_modes,
};

static int nt36525b_dijing_bl_update_status(struct backlight_device *bl)
{
	struct nt36525b_dijing *ctx = bl_get_data(bl);
	u16 brightness = backlight_get_brightness(bl);
	u8 payload[3] = { 0x51, (brightness >> 8) & 0x07, brightness & 0xff };
	ssize_t ret;

	if (!ctx->panel.prepared)
		return 0;

	ret = mipi_dsi_dcs_write_buffer(ctx->dsi, payload, sizeof(payload));
	return ret < 0 ? ret : 0;
}

static const struct backlight_ops nt36525b_dijing_bl_ops = {
	.update_status = nt36525b_dijing_bl_update_status,
};

static int nt36525b_dijing_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct nt36525b_dijing *ctx;
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = 2047,
		.brightness = 1474,
	};
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct nt36525b_dijing, panel,
				   &nt36525b_dijing_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->from_lk = lk_handoff && gpiod_get_direction(ctx->reset_gpio) == 0 &&
		       gpiod_get_value_cansleep(ctx->reset_gpio) == 0;
	ctx->dsi = dsi;
	ctx->panel.prepare_prev_first = true;

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
			  MIPI_DSI_MODE_LPM | MIPI_DSI_CLOCK_NON_CONTINUOUS;
	mipi_dsi_set_drvdata(dsi, ctx);

	ctx->panel.backlight = devm_backlight_device_register(dev, dev_name(dev),
							      dev, ctx,
							      &nt36525b_dijing_bl_ops,
							      &props);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to register backlight\n");

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static void nt36525b_dijing_remove(struct mipi_dsi_device *dsi)
{
	struct nt36525b_dijing *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id nt36525b_dijing_of_match[] = {
	{ .compatible = "xiaomi,dandelion-nt36525b-dijing" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, nt36525b_dijing_of_match);

static struct mipi_dsi_driver nt36525b_dijing_driver = {
	.probe = nt36525b_dijing_probe,
	.remove = nt36525b_dijing_remove,
	.driver = {
		.name = "panel-novatek-nt36525b-dijing",
		.of_match_table = nt36525b_dijing_of_match,
	},
};
module_mipi_dsi_driver(nt36525b_dijing_driver);

MODULE_DESCRIPTION("Novatek NT36525B BOE/Dijing 720x1600 MIPI DSI panel driver");
MODULE_LICENSE("GPL");
