// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_hwmon.c - Standard hwmon interface (fans, temps, PWM, power caps)
 *                    and per-fan manual anti-stall watchdog.
 */

#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/hwmon.h>
#include <linux/jiffies.h>
#include <linux/minmax.h>
#include <linux/string.h>

#include "clevo_ec.h"

#define CLEVO_WATCHDOG_INTERVAL_MS	5000

static void clevo_parse_label_list(const char *raw, char store[][24],
				   const char **ptrs, const char *fallback_prefix)
{
	char tmp[128];
	char *p = tmp;
	int i;

	strscpy(tmp, raw, sizeof(tmp));
	for (i = 0; i < CLEVO_EC_MAX_CH; i++) {
		char *tok = strsep(&p, ",");

		if (tok && *tok)
			strscpy(store[i], tok, 24);
		else
			snprintf(store[i], 24, "%s%d", fallback_prefix, i + 1);
		ptrs[i] = store[i];
	}
}

static u16 clevo_read16_by_endian(const struct clevo_ec_data *data, u16 off)
{
	return clevo_params.rpm_endian ? clevo_ec_read16_be(data, off)
				       : clevo_ec_read16_le(data, off);
}

u16 clevo_ec_read_rpm_channel(const struct clevo_ec_data *data, int channel)
{
	return clevo_read16_by_endian(data, clevo_params.rpm_offsets[channel]);
}

static long clevo_ec_fan_load(const struct clevo_ec_data *data, int channel)
{
	int fc = (channel < (int)clevo_params.nr_fans) ? channel : 0;
	u16 rpm, hi;

	if (fc >= CLEVO_EC_MAX_CH)
		fc = 0;

	rpm = clevo_ec_read_rpm_channel(data, fc);
	hi = clevo_params.pwm_rpm_max[fc];

	if (hi <= clevo_params.pwm_rpm_min || rpm <= clevo_params.pwm_rpm_min)
		return 0;
	if (rpm >= hi)
		return 255;

	return (long)(rpm - clevo_params.pwm_rpm_min) * 255 /
	       (hi - clevo_params.pwm_rpm_min);
}

/*
 * Restore all manual fans back to EC automatic control.
 * Caller must NOT hold state_lock.
 */
void clevo_ec_hwmon_restore_auto(struct clevo_ec_data *data)
{
	unsigned long mask;
	int i;

	mutex_lock(&data->state_lock);
	mask = data->manual_mask;
	if (!mask) {
		mutex_unlock(&data->state_lock);
		return;
	}

	if (clevo_params.pwm_mode == 0) {
		for_each_set_bit(i, &mask, CLEVO_EC_MAX_CH) {
			if (clevo_ec_set_fan_auto(data, i))
				dev_warn(data->dev,
					 "failed to restore fan%d to auto\n",
					 i + 1);
			data->pwm_cache[i] = 0;
		}
	} else {
		clevo_ec_write8(data, clevo_params.pwm_offset, 0);
		if (clevo_ec_set_fan_manual_legacy(data, false))
			dev_warn(data->dev,
				 "failed to restore legacy XFAN mode to auto\n");
	}
	data->manual_mask = 0;
	mutex_unlock(&data->state_lock);
}

static void clevo_ec_watchdog_work(struct work_struct *work)
{
	struct clevo_ec_data *data =
		container_of(to_delayed_work(work), struct clevo_ec_data, watchdog);
	bool cpu_manual, any_manual;
	unsigned long rpm1;

	mutex_lock(&data->state_lock);
	any_manual = (data->manual_mask != 0);
	cpu_manual = test_bit(0, &data->manual_mask) ||
		     (clevo_params.pwm_mode != 0 && any_manual);
	mutex_unlock(&data->state_lock);

	if (!any_manual)
		return;

	if (cpu_manual) {
		rpm1 = (unsigned long)clevo_ec_read_rpm_channel(data, 0) *
		       clevo_params.rpm_scale;
		if (rpm1 < clevo_params.min_rpm) {
			dev_warn(data->dev,
				 "watchdog: fan1=%lu RPM < min_rpm=%u in manual mode; restoring EC auto\n",
				 rpm1, clevo_params.min_rpm);
			clevo_ec_hwmon_restore_auto(data);
			return;
		}
	}

	mutex_lock(&data->state_lock);
	if (data->manual_mask)
		schedule_delayed_work(&data->watchdog,
				      msecs_to_jiffies(CLEVO_WATCHDOG_INTERVAL_MS));
	mutex_unlock(&data->state_lock);
}

void clevo_ec_hwmon_suspend(struct clevo_ec_data *data)
{
	cancel_delayed_work_sync(&data->watchdog);
	clevo_ec_hwmon_restore_auto(data);
}

void clevo_ec_hwmon_cleanup(void *arg)
{
	struct clevo_ec_data *data = arg;

	/*
	 * Invoked by devm AFTER hwmon/LED/battery sysfs groups are unregistered,
	 * so no concurrent sysfs writer can re-arm the watchdog.
	 */
	cancel_delayed_work_sync(&data->watchdog);
	clevo_ec_hwmon_restore_auto(data);
}

/* --- hwmon_ops --- */

static umode_t clevo_hwmon_is_visible(const void *drvdata,
				      enum hwmon_sensor_types type,
				      u32 attr, int channel)
{
	if (channel < 0 || channel >= CLEVO_EC_MAX_CH)
		return 0;

	switch (type) {
	case hwmon_fan:
		if (channel >= (int)clevo_params.nr_fans)
			return 0;
		return 0444;

	case hwmon_temp:
		if (channel >= (int)clevo_params.nr_temps)
			return 0;
		if (attr == hwmon_temp_crit && channel != 0)
			return 0;
		return 0444;

	case hwmon_pwm:
		if (channel >= (int)clevo_params.nr_pwm)
			return 0;
		if (attr == hwmon_pwm_input) {
			if (clevo_params.pwm_source)
				return 0444;
			return clevo_params.pwm_write ? 0644 : 0444;
		}
		if (attr == hwmon_pwm_enable)
			return clevo_params.pwm_write ? 0644 : 0444;
		return 0;

	case hwmon_power:
		if (channel > 1)
			return 0;
		if (attr == hwmon_power_cap)
			return clevo_params.power_write ? 0644 : 0444;
		return 0;

	default:
		return 0;
	}
}

static int clevo_hwmon_read(struct device *dev, enum hwmon_sensor_types type,
			    u32 attr, int channel, long *val)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	static const ushort sf_offs[CLEVO_EC_MAX_CH] = {
		EC_SF1R, EC_SF2R, EC_SF3R, EC_SF4R
	};

	if (channel < 0 || channel >= CLEVO_EC_MAX_CH)
		return -EINVAL;

	switch (type) {
	case hwmon_fan:
		if (attr == hwmon_fan_input) {
			*val = (long)clevo_ec_read_rpm_channel(data, channel) *
			       clevo_params.rpm_scale;
			return 0;
		}
		if (attr == hwmon_fan_target) {
			*val = (long)clevo_read16_by_endian(data, sf_offs[channel]);
			return 0;
		}
		return -EOPNOTSUPP;

	case hwmon_temp:
		if (attr == hwmon_temp_input) {
			*val = (long)clevo_ec_read8(data, clevo_params.temp_offsets[channel]) *
			       1000L;
			return 0;
		}
		if (attr == hwmon_temp_crit) {
			*val = (long)clevo_params.crit_temp * 1000L;
			return 0;
		}
		return -EOPNOTSUPP;

	case hwmon_pwm:
		if (attr == hwmon_pwm_enable) {
			int fm = clevo_ec_fn_max_state(data);
			bool is_manual;

			if (fm == 1) {
				*val = 0;
				return 0;
			}
			mutex_lock(&data->state_lock);
			if (clevo_params.pwm_mode == 0)
				is_manual = test_bit(channel, &data->manual_mask);
			else
				is_manual = (data->manual_mask != 0);
			mutex_unlock(&data->state_lock);

			*val = is_manual ? 1 : 2;
			return 0;
		}
		if (attr == hwmon_pwm_input) {
			if (clevo_params.pwm_source) {
				*val = clevo_ec_fan_load(data, channel);
			} else if (clevo_params.pwm_mode == 0) {
				mutex_lock(&data->state_lock);
				*val = data->pwm_cache[channel];
				mutex_unlock(&data->state_lock);
			} else {
				*val = clevo_ec_read8(data, clevo_params.pwm_offset);
			}
			return 0;
		}
		return -EOPNOTSUPP;

	case hwmon_power:
		if (attr == hwmon_power_cap && channel <= 1) {
			u16 off = (channel == 0) ? EC_PL1T : EC_PL2T;
			u16 mirror = clevo_ec_read16_le(data, off);

			*val = (long)clevo_ec_power_cap_mw(data, channel, mirror) * 1000L;
			return 0;
		}
		return -EOPNOTSUPP;

	default:
		return -EOPNOTSUPP;
	}
}

static int clevo_hwmon_read_string(struct device *dev,
				   enum hwmon_sensor_types type,
				   u32 attr, int channel, const char **str)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);

	if (channel < 0 || channel >= CLEVO_EC_MAX_CH)
		return -EINVAL;

	if (type == hwmon_fan && attr == hwmon_fan_label) {
		*str = data->fan_labels[channel];
		return 0;
	}
	if (type == hwmon_temp && attr == hwmon_temp_label) {
		*str = data->temp_labels[channel];
		return 0;
	}
	return -EOPNOTSUPP;
}

static int clevo_hwmon_write_power(struct clevo_ec_data *data, int channel, long val)
{
	u32 req_mw, max_u16_mw;
	u16 off, mw, old;

	if (channel < 0 || channel > 1)
		return -EINVAL;
	if (!clevo_params.power_write)
		return -EPERM;
	if (val < 0)
		return -EINVAL;

	req_mw = (u32)(val / 1000L);
	max_u16_mw = min_t(u32, clevo_params.power_cap_max_mw, U16_MAX);
	if (req_mw > U16_MAX) {
		dev_warn(data->dev,
			 "power%d_cap: EC PL%dT register is 16-bit (max %u mW); clamping %u mW\n",
			 channel + 1, channel + 1, max_u16_mw, req_mw);
	}
	mw = (u16)clamp_t(u32, req_mw,
			  min_t(u32, clevo_params.power_cap_min_mw, max_u16_mw),
			  max_u16_mw);

	if (clevo_ec_is_flashing(data))
		return -EBUSY;

	off = (channel == 0) ? EC_PL1T : EC_PL2T;
	mutex_lock(&data->ec_lock);
	old = clevo_ec_read16_le(data, off);
	if (old != mw)
		clevo_ec_write16_le(data, off, mw);
	mutex_unlock(&data->ec_lock);

	if (old != mw)
		dev_info(data->dev, "%s: %u -> %u mW (readback %u)\n",
			 channel == 0 ? "PL1T(Fast)" : "PL2T(Long)",
			 old, mw, clevo_ec_read16_le(data, off));
	return 0;
}

static int clevo_hwmon_write_pwm(struct clevo_ec_data *data, int channel, long val)
{
	u8 duty;
	int ret;

	if (clevo_params.pwm_source)
		return -EPERM;
	if (val < 0 || val > 255)
		return -EINVAL;
	if (clevo_ec_is_flashing(data))
		return -EBUSY;

	if (clevo_params.pwm_mode == 0) {
		duty = (u8)val;
		if (duty < clevo_params.pwm_min_duty) {
			dev_warn(data->dev,
				 "pwm%d=%u below pwm_min_duty=%u; clamping\n",
				 channel + 1, duty, clevo_params.pwm_min_duty);
			duty = (u8)clevo_params.pwm_min_duty;
		}

		mutex_lock(&data->state_lock);
		ret = clevo_ec_set_fan_duty(data, channel, duty);
		if (!ret) {
			bool was_empty = (data->manual_mask == 0);

			data->pwm_cache[channel] = duty;
			set_bit(channel, &data->manual_mask);
			if (was_empty)
				schedule_delayed_work(&data->watchdog,
						      msecs_to_jiffies(CLEVO_WATCHDOG_INTERVAL_MS));
		}
		mutex_unlock(&data->state_lock);

		if (ret) {
			dev_err(data->dev, "FCMD 0xC1 failed for fan%d: %d\n",
				channel + 1, ret);
			return ret;
		}
		return 0;
	}

	clevo_ec_write8(data, clevo_params.pwm_offset, (u8)val);
	return 0;
}

static int clevo_hwmon_write_pwm_enable(struct clevo_ec_data *data, int channel, long val)
{
	bool manual;
	bool arm_wdt = false;
	bool stop_wdt = false;
	int ret;

	if (val == 1)
		manual = true;
	else if (val == 2)
		manual = false;
	else if (val == 0)
		return -EOPNOTSUPP;
	else
		return -EINVAL;

	mutex_lock(&data->state_lock);
	if (clevo_params.pwm_mode == 0) {
		if (manual) {
			u8 d0 = max_t(u8, data->pwm_cache[channel],
				      (u8)clevo_params.pwm_min_duty);

			ret = clevo_ec_set_fan_duty(data, channel, d0);
			if (!ret) {
				bool was_empty = (data->manual_mask == 0);

				data->pwm_cache[channel] = d0;
				set_bit(channel, &data->manual_mask);
				arm_wdt = was_empty;
			}
		} else {
			ret = clevo_ec_set_fan_auto(data, channel);
			if (!ret) {
				data->pwm_cache[channel] = 0;
				clear_bit(channel, &data->manual_mask);
				stop_wdt = (data->manual_mask == 0);
			}
		}
	} else {
		if (manual)
			dev_info(data->dev,
				 "entering legacy XFAN manual mode (XFAN=%u, fan1=%u RPM)\n",
				 clevo_ec_read8(data, clevo_params.pwm_offset),
				 clevo_ec_read_rpm_channel(data, 0));
		ret = clevo_ec_set_fan_manual_legacy(data, manual);
		if (!ret) {
			if (manual) {
				arm_wdt = (data->manual_mask == 0);
				data->manual_mask = BIT(0);
			} else {
				data->manual_mask = 0;
				stop_wdt = true;
			}
		}
	}
	mutex_unlock(&data->state_lock);

	if (ret) {
		dev_err(data->dev, "failed to switch fan%d to %s: %d\n",
			channel + 1, manual ? "manual" : "auto", ret);
		return ret;
	}

	if (arm_wdt) {
		schedule_delayed_work(&data->watchdog,
				      msecs_to_jiffies(CLEVO_WATCHDOG_INTERVAL_MS));
	} else if (stop_wdt) {
		cancel_delayed_work_sync(&data->watchdog);
		mutex_lock(&data->state_lock);
		if (data->manual_mask)
			schedule_delayed_work(&data->watchdog,
					      msecs_to_jiffies(CLEVO_WATCHDOG_INTERVAL_MS));
		mutex_unlock(&data->state_lock);
	}

	dev_info(data->dev, "fan%d control -> %s\n",
		 channel + 1, manual ? "manual" : "auto");
	return 0;
}

static int clevo_hwmon_write(struct device *dev, enum hwmon_sensor_types type,
			     u32 attr, int channel, long val)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);

	if (type == hwmon_power && attr == hwmon_power_cap)
		return clevo_hwmon_write_power(data, channel, val);

	if (!clevo_params.pwm_write)
		return -EPERM;
	if (channel < 0 || channel >= CLEVO_EC_MAX_CH)
		return -EINVAL;

	if (type == hwmon_pwm && attr == hwmon_pwm_input)
		return clevo_hwmon_write_pwm(data, channel, val);
	if (type == hwmon_pwm && attr == hwmon_pwm_enable)
		return clevo_hwmon_write_pwm_enable(data, channel, val);

	return -EOPNOTSUPP;
}

static const struct hwmon_ops clevo_hwmon_ops = {
	.is_visible	= clevo_hwmon_is_visible,
	.read		= clevo_hwmon_read,
	.read_string	= clevo_hwmon_read_string,
	.write		= clevo_hwmon_write,
};

#define CLEVO_FAN_CFG		(HWMON_F_INPUT | HWMON_F_LABEL | HWMON_F_TARGET)
#define CLEVO_PWM_CFG		(HWMON_PWM_INPUT | HWMON_PWM_ENABLE)

static const struct hwmon_channel_info * const clevo_hwmon_info[] = {
	HWMON_CHANNEL_INFO(fan,
			   CLEVO_FAN_CFG, CLEVO_FAN_CFG,
			   CLEVO_FAN_CFG, CLEVO_FAN_CFG),
	HWMON_CHANNEL_INFO(temp,
			   HWMON_T_INPUT | HWMON_T_CRIT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(pwm,
			   CLEVO_PWM_CFG, CLEVO_PWM_CFG,
			   CLEVO_PWM_CFG, CLEVO_PWM_CFG),
	HWMON_CHANNEL_INFO(power,
			   HWMON_P_CAP, HWMON_P_CAP),
	NULL
};

static const struct hwmon_chip_info clevo_hwmon_chip_info = {
	.ops	= &clevo_hwmon_ops,
	.info	= clevo_hwmon_info,
};

static const struct attribute_group *clevo_hwmon_extra_groups[] = {
	&clevo_profile_group,
	&clevo_bat_hwmon_group,
	&clevo_debug_group,
	NULL
};

int clevo_ec_hwmon_init(struct clevo_ec_data *data)
{
	int ret;

	clevo_parse_label_list(clevo_params.fan_labels_raw,
			       data->fan_label_store, data->fan_labels, "fan");
	clevo_parse_label_list(clevo_params.temp_labels_raw,
			       data->temp_label_store, data->temp_labels, "ec");

	INIT_DELAYED_WORK(&data->watchdog, clevo_ec_watchdog_work);

	/*
	 * Register cleanup BEFORE registering hwmon so LIFO devm teardown
	 * unregisters hwmon sysfs first, then stops watchdog & restores auto.
	 */
	ret = devm_add_action_or_reset(data->dev, clevo_ec_hwmon_cleanup, data);
	if (ret)
		return ret;

	data->hwmon_dev = devm_hwmon_device_register_with_info(
		data->dev, DRIVER_NAME, data,
		&clevo_hwmon_chip_info, clevo_hwmon_extra_groups);
	if (IS_ERR(data->hwmon_dev))
		return PTR_ERR(data->hwmon_dev);

	return 0;
}
