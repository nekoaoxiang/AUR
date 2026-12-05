// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_led.c - Keyboard RGB multicolor LED class device
 *
 * Verified on COLORFIRE MEOW R16 24H (single-zone RGB):
 *   Color:      FCMD 0xCA, FDAT=zone+3, FBUF=B, FBF1=R, FBF2=G
 *   Brightness: FCMD 0xC4, FDAT=0x02, FBUF=0..255
 */

#include <linux/device.h>
#include <linux/leds.h>
#include <linux/led-class-multicolor.h>

#include "clevo_ec.h"

static int clevo_rgb_apply(struct clevo_ec_data *data, u8 r, u8 g, u8 b)
{
	return clevo_ec_cmd(data, 5, 0, EC_CMD_KB_COLOR,
			    (u8)(clevo_params.rgb_zone + EC_KB_ZONE_BASE),
			    b, r, g, 0, NULL);
}

static int clevo_rgb_set_bright(struct clevo_ec_data *data, u8 v)
{
	return clevo_ec_cmd(data, 3, 0, EC_CMD_KB_LED, 0x02, v, 0, 0, 0, NULL);
}

static int clevo_kbd_brightness_set(struct led_classdev *cdev,
				    enum led_brightness b)
{
	struct led_classdev_mc *mc = lcdev_to_mccdev(cdev);
	struct clevo_ec_data *data =
		container_of(mc, struct clevo_ec_data, kbd_mc);
	u8 r, g, bl;
	int ret;

	if (clevo_ec_is_flashing(data))
		return -EBUSY;

	mutex_lock(&data->state_lock);

	/*
	 * Keep intensity as unscaled color and hand overall brightness directly
	 * to EC brightness register (0xC4/0x02) to avoid double scaling.
	 */
	r = (u8)mc->subled_info[0].intensity;
	g = (u8)mc->subled_info[1].intensity;
	bl = (u8)mc->subled_info[2].intensity;

	mc->subled_info[0].brightness = r;
	mc->subled_info[1].brightness = g;
	mc->subled_info[2].brightness = bl;

	ret = clevo_rgb_set_bright(data, (u8)b);
	if (!ret)
		ret = clevo_rgb_apply(data, r, g, bl);

	if (!ret) {
		data->rgb_cache[0] = r;
		data->rgb_cache[1] = g;
		data->rgb_cache[2] = bl;
		data->rgb_bright = (u8)b;
	}

	mutex_unlock(&data->state_lock);
	return ret;
}

int clevo_ec_led_init(struct clevo_ec_data *data)
{
	int i, ret;

	if (!clevo_params.rgb_enable)
		return 0;

	/*
	 * Seed initial color from EC KLCR/G/B without pushing a command so
	 * loading the driver does not overwrite the user's current backlight.
	 */
	data->rgb_cache[0] = clevo_ec_read8(data, EC_KLCR);
	data->rgb_cache[1] = clevo_ec_read8(data, EC_KLCR_G);
	data->rgb_cache[2] = clevo_ec_read8(data, EC_KLCR_B);
	data->rgb_bright = 128;

	data->kbd_subled[0].color_index = LED_COLOR_ID_RED;
	data->kbd_subled[0].channel = 0;
	data->kbd_subled[1].color_index = LED_COLOR_ID_GREEN;
	data->kbd_subled[1].channel = 1;
	data->kbd_subled[2].color_index = LED_COLOR_ID_BLUE;
	data->kbd_subled[2].channel = 2;

	for (i = 0; i < 3; i++) {
		data->kbd_subled[i].intensity = data->rgb_cache[i];
		data->kbd_subled[i].brightness = data->rgb_cache[i];
	}

	data->kbd_mc.led_cdev.name = "rgb:kbd_backlight";
	data->kbd_mc.led_cdev.max_brightness = 255;
	data->kbd_mc.led_cdev.brightness = data->rgb_bright;
	data->kbd_mc.led_cdev.brightness_set_blocking = clevo_kbd_brightness_set;
	data->kbd_mc.led_cdev.flags = LED_CORE_SUSPENDRESUME;
	data->kbd_mc.num_colors = 3;
	data->kbd_mc.subled_info = data->kbd_subled;

	ret = devm_led_classdev_multicolor_register(data->dev, &data->kbd_mc);
	if (ret) {
		dev_warn(data->dev, "keyboard RGB LED registration failed: %d\n", ret);
		return ret;
	}

	dev_info(data->dev,
		 "keyboard RGB registered: rgb:kbd_backlight (seed R=%u G=%u B=%u, brightness=%u)\n",
		 data->rgb_cache[0], data->rgb_cache[1], data->rgb_cache[2],
		 data->rgb_bright);
	return 0;
}
