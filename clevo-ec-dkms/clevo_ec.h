/* SPDX-License-Identifier: GPL-2.0 */
/*
 * clevo_ec.h - Internal shared definitions for clevo_ec kernel module
 */
#ifndef _CLEVO_EC_H
#define _CLEVO_EC_H

#include <linux/types.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/leds.h>
#include <linux/led-class-multicolor.h>
#include <linux/hwmon.h>
#include <linux/device.h>
#include <acpi/battery.h>

#include "clevo_ec_regs.h"

#define DRIVER_NAME		"clevo_ec"
#define DRIVER_VERSION		"3.0.1"
#define CLEVO_EC_MAX_CH		4
#define CLEVO_PROFILE_COUNT	4

struct clevo_ec_profile_info {
	const char *name;
	const char *label;
	u8 ccmo;
	u16 spt;
	u16 fpt;
	u16 lpt;
	u16 thm;
};

struct clevo_ec_params {
	ushort rpm_offsets[CLEVO_EC_MAX_CH];
	ushort temp_offsets[CLEVO_EC_MAX_CH];
	ushort pwm_rpm_max[CLEVO_EC_MAX_CH];
	ushort pwm_offset;
	uint nr_fans;
	uint nr_temps;
	uint nr_pwm;
	uint pwm_mode;
	uint pwm_source;
	uint pwm_rpm_min;
	uint pwm_min_duty;
	uint pwm_ec_max;
	uint min_rpm;
	uint crit_temp;
	uint rpm_endian;
	uint rpm_scale;
	uint rgb_zone;
	uint power_cap_min_mw;
	uint power_cap_max_mw;
	bool pwm_write;
	bool power_write;
	bool battery_write;
	bool curve_write;
	bool rgb_enable;
	bool allow_poke;
	bool debug_attrs;
	char fan_labels_raw[128];
	char temp_labels_raw[64];
};

struct clevo_ec_data {
	struct device *dev;
	struct device *hwmon_dev;

	void __iomem *ec_base;
	void __iomem *ogns_base;

	struct mutex ec_lock;		/* serializes FCMD mailbox + multi-step EC ops */
	struct mutex state_lock;	/* protects driver cached state */

	/* Fan / PWM state (protected by state_lock) */
	unsigned long manual_mask;	/* bit i = channel i in manual mode */
	u8 pwm_cache[CLEVO_EC_MAX_CH];
	struct delayed_work watchdog;

	/* Parsed hwmon labels */
	char fan_label_store[CLEVO_EC_MAX_CH][24];
	const char *fan_labels[CLEVO_EC_MAX_CH];
	char temp_label_store[CLEVO_EC_MAX_CH][24];
	const char *temp_labels[CLEVO_EC_MAX_CH];

	/* Keyboard multicolor LED */
	struct led_classdev_mc kbd_mc;
	struct mc_subled kbd_subled[3];
	u8 rgb_cache[3];
	u8 rgb_bright;

	/* Battery hook */
	struct acpi_battery_hook bat_hook;
	struct power_supply *bat_psy;	/* currently hooked BAT0 (protected by state_lock) */

	/* Debug raw_cmd cache (protected by state_lock) */
	u8 raw_cmd_echo[7];
	u8 raw_cmd_resp[6];
	int raw_cmd_ret;
};

extern struct clevo_ec_params clevo_params;
extern const struct clevo_ec_profile_info clevo_profiles[CLEVO_PROFILE_COUNT];

/* --- clevo_ec_core.c --- */
bool clevo_ec_window_reserved(void);
u8 clevo_ec_read8(const struct clevo_ec_data *data, u16 off);
void clevo_ec_write8(const struct clevo_ec_data *data, u16 off, u8 val);
u16 clevo_ec_read16_be(const struct clevo_ec_data *data, u16 off);
u16 clevo_ec_read16_le(const struct clevo_ec_data *data, u16 off);
void clevo_ec_write16_le(const struct clevo_ec_data *data, u16 off, u16 val);
bool clevo_ec_is_flashing(const struct clevo_ec_data *data);

int clevo_ec_cmd(struct clevo_ec_data *data, u8 len, u8 flags, u8 cmd,
		 u8 fdat, u8 fbuf, u8 fbf1, u8 fbf2, u8 fbf3, u8 resp[6]);
int clevo_ec_fn_max_state(struct clevo_ec_data *data);
int clevo_ec_set_fan_duty(struct clevo_ec_data *data, int channel, u8 duty);
int clevo_ec_set_fan_auto(struct clevo_ec_data *data, int channel);
int clevo_ec_set_fan_manual_legacy(struct clevo_ec_data *data, bool manual);

u8 clevo_ogns_read8(const struct clevo_ec_data *data, u16 off);
u16 clevo_ogns_read16(const struct clevo_ec_data *data, u16 off);
u32 clevo_ogns_read32(const struct clevo_ec_data *data, u16 off);
void clevo_ogns_write8(const struct clevo_ec_data *data, u16 off, u8 val);
void clevo_ogns_write32(const struct clevo_ec_data *data, u16 off, u32 val);

int clevo_acpi_zevt_call(u8 func, const u8 payload[4], unsigned long long *ret_val);
int clevo_acpi_read_int(const char *path);
int clevo_acpi_read_ccmo(void);
int clevo_acpi_eval_dd25(struct device *dev);

int clevo_profile_index_by_name(const char *name);
int clevo_profile_index_by_ccmo(unsigned int ccmo);
int clevo_profile_index_by_alias(const char *name);
u32 clevo_ec_power_cap_mw(const struct clevo_ec_data *data, int channel, u16 mirror);

/* --- clevo_ec_hwmon.c --- */
u16 clevo_ec_read_rpm_channel(const struct clevo_ec_data *data, int channel);
int clevo_ec_hwmon_init(struct clevo_ec_data *data);
void clevo_ec_hwmon_restore_auto(struct clevo_ec_data *data);
void clevo_ec_hwmon_suspend(struct clevo_ec_data *data);
void clevo_ec_hwmon_cleanup(void *arg);

/* --- clevo_ec_led.c --- */
int clevo_ec_led_init(struct clevo_ec_data *data);

/* --- clevo_ec_battery.c --- */
int clevo_ec_battery_init(struct clevo_ec_data *data);
extern const struct attribute_group clevo_bat_hwmon_group;

/* --- clevo_ec_profile.c --- */
extern const struct attribute_group clevo_profile_group;

/* --- clevo_ec_debug.c --- */
extern const struct attribute_group clevo_debug_group;

#endif /* _CLEVO_EC_H */
