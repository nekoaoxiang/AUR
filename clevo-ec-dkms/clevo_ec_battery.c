// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_battery.c - Battery charge control thresholds via ACPI battery_hook
 *
 * Exposes standard charge_control_start_threshold / charge_control_end_threshold
 * on /sys/class/power_supply/BAT* (for upower / KDE / GNOME) as well as a
 * fallback copy on the clevo_ec hwmon device.
 *
 * Protocol (DSDT \_SB.DCHU.ZEVT):
 *   Write thresholds (NVS): ZEVT(1, 0x76, {BSCP, BTCP, 0, 0x06})
 *   Apply to EC + Notify:   ZEVT(1, 0x76, {baee>>1, 0, 0, 0x05}) -> ECMD 0xCB
 *   Readback (NVS):         ZEVT(1, 0x77) -> (BAEE>>1)|(BSCP<<8)|(BTCP<<16)
 */

#include <linux/device.h>
#include <linux/power_supply.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <acpi/battery.h>

#include "clevo_ec.h"

/*
 * Pointer used strictly by BAT* sysfs attributes (whose dev->drvdata belongs
 * to power_supply, not clevo_ec_data). Cleared via devm action AFTER
 * devm_battery_hook_register() unregisters the hook synchronously.
 */
static struct clevo_ec_data *clevo_bat_ctx;

static int clevo_bat_read_nvs(const struct clevo_ec_data *data,
			      u8 *baee, u8 *btcp, u8 *bscp)
{
	if (!data->ogns_base)
		return -ENODEV;

	if (baee)
		*baee = (u8)(clevo_ogns_read8(data, CLEVO_OGNS_BAEE) >> 1);
	if (btcp)
		*btcp = clevo_ogns_read8(data, CLEVO_OGNS_BTCP);
	if (bscp)
		*bscp = clevo_ogns_read8(data, CLEVO_OGNS_BSCP);
	return 0;
}

static int clevo_bat_read(const struct clevo_ec_data *data,
			  u8 *baee, u8 *btcp, u8 *bscp)
{
	unsigned long long v = 0;
	int ret = clevo_acpi_zevt_call(CLEVO_ZEVT_BAT_GET, NULL, &v);

	if (!ret && v != ~0ULL) {
		if (baee)
			*baee = (u8)(v & 0xFF);
		if (bscp)
			*bscp = (u8)((v >> 8) & 0xFF);
		if (btcp)
			*btcp = (u8)((v >> 16) & 0xFF);
		return 0;
	}
	return clevo_bat_read_nvs(data, baee, btcp, bscp);
}

static int clevo_bat_write(struct clevo_ec_data *data, u8 btcp, u8 bscp, u8 baee)
{
	u8 payload[4];
	int ret;

	/* 1) Update NVS thresholds */
	payload[0] = bscp;
	payload[1] = btcp;
	payload[2] = 0;
	payload[3] = CLEVO_ZEVT_BAT_SUB_THR;
	ret = clevo_acpi_zevt_call(CLEVO_ZEVT_BAT_SET, payload, NULL);
	if (ret) {
		dev_warn(data->dev,
			 "battery: ZEVT 0x76/0x06 unavailable (%d); falling back to NVS + ECMD 0xCB\n",
			 ret);
		goto direct;
	}

	/* 2) Apply to EC via ZEVT 0x76/0x05 */
	payload[0] = baee;
	payload[1] = 0;
	payload[2] = 0;
	payload[3] = CLEVO_ZEVT_BAT_SUB_APPLY;
	ret = clevo_acpi_zevt_call(CLEVO_ZEVT_BAT_SET, payload, NULL);
	if (!ret)
		return 0;

	dev_warn(data->dev,
		 "battery: ZEVT 0x76/0x05 failed (%d); falling back to direct ECMD 0xCB\n",
		 ret);

direct:
	if (data->ogns_base) {
		clevo_ogns_write8(data, CLEVO_OGNS_BSCP, bscp);
		clevo_ogns_write8(data, CLEVO_OGNS_BTCP, btcp);
		clevo_ogns_write8(data, CLEVO_OGNS_BAEE, (u8)(baee << 1));
	}

	return clevo_ec_cmd(data, 4, 0, EC_CMD_BAT_CHARGE,
			    btcp, bscp, (u8)(baee << 1), 0, 0, NULL);
}

static void clevo_bat_normalize(u8 *btcp, u8 *bscp)
{
	u8 t = *btcp;
	u8 s = *bscp;

	if (t < CLEVO_BAT_STOP_MIN || t > CLEVO_BAT_STOP_MAX) {
		t = CLEVO_BAT_STOP_MAX;
		s = CLEVO_BAT_STOP_MAX - CLEVO_BAT_START_GAP;
	} else if (s >= t) {
		s = (t > CLEVO_BAT_START_GAP) ? (t - CLEVO_BAT_START_GAP) : 0;
	}
	*btcp = t;
	*bscp = s;
}

static int clevo_bat_commit(struct clevo_ec_data *data,
			    u8 btcp, u8 bscp, u8 baee, const char *what)
{
	u8 rb_baee = 0, rb_btcp = 0, rb_bscp = 0;
	struct power_supply *psy;
	int ret;

	ret = clevo_bat_write(data, btcp, bscp, baee);
	if (ret) {
		dev_warn(data->dev, "battery[%s]: write failed (%d)\n", what, ret);
		return ret;
	}

	ret = clevo_bat_read(data, &rb_baee, &rb_btcp, &rb_bscp);
	if (ret) {
		dev_warn(data->dev, "battery[%s]: readback failed (%d)\n", what, ret);
		return ret;
	}

	dev_info(data->dev,
		 "battery[%s]: stop=%u%% start=%u%% limit=%s (BAEE=0x%02X)\n",
		 what, rb_btcp, rb_bscp,
		 (rb_baee & CLEVO_BAT_BAEE_LIMIT) ? "on" : "off",
		 (u8)(rb_baee << 1));

	if (rb_btcp != btcp || rb_bscp != bscp)
		dev_warn(data->dev,
			 "battery[%s]: readback mismatch (wrote %u/%u, read %u/%u)\n",
			 what, btcp, bscp, rb_btcp, rb_bscp);

	psy = data->bat_psy;
	if (psy)
		power_supply_changed(psy);

	return 0;
}

/* --- Shared show/store implementations --- */

static ssize_t clevo_bat_show_end(struct clevo_ec_data *data, char *buf)
{
	u8 baee = 0, btcp = 0, bscp = 0;
	int ret;

	if (!data)
		return -ENODEV;

	ret = clevo_bat_read(data, &baee, &btcp, &bscp);
	if (ret)
		return ret;
	clevo_bat_normalize(&btcp, &bscp);
	return sysfs_emit(buf, "%u\n", btcp);
}

static ssize_t clevo_bat_store_end(struct clevo_ec_data *data,
				   const char *buf, size_t count)
{
	u8 baee = 0, btcp = 0, bscp = 0;
	unsigned int val;
	int ret;

	if (!data)
		return -ENODEV;
	if (!clevo_params.battery_write)
		return -EPERM;
	if (kstrtouint(buf, 10, &val))
		return -EINVAL;
	if (val < CLEVO_BAT_STOP_MIN || val > CLEVO_BAT_STOP_MAX) {
		dev_warn(data->dev,
			 "battery: end threshold must be %u..%u%%\n",
			 CLEVO_BAT_STOP_MIN, CLEVO_BAT_STOP_MAX);
		return -EINVAL;
	}

	mutex_lock(&data->state_lock);
	ret = clevo_bat_read(data, &baee, &btcp, &bscp);
	if (!ret) {
		clevo_bat_normalize(&btcp, &bscp);
		if (bscp >= val)
			bscp = (val > CLEVO_BAT_START_GAP) ?
			       (u8)(val - CLEVO_BAT_START_GAP) : 0;
		baee = (u8)((baee & ~CLEVO_BAT_BAEE_LIMIT) |
			    (val < CLEVO_BAT_STOP_MAX ? CLEVO_BAT_BAEE_LIMIT : 0));
		ret = clevo_bat_commit(data, (u8)val, bscp, baee, "end");
	}
	mutex_unlock(&data->state_lock);

	return ret ? ret : (ssize_t)count;
}

static ssize_t clevo_bat_show_start(struct clevo_ec_data *data, char *buf)
{
	u8 baee = 0, btcp = 0, bscp = 0;
	int ret;

	if (!data)
		return -ENODEV;

	ret = clevo_bat_read(data, &baee, &btcp, &bscp);
	if (ret)
		return ret;
	clevo_bat_normalize(&btcp, &bscp);
	return sysfs_emit(buf, "%u\n", bscp);
}

static ssize_t clevo_bat_store_start(struct clevo_ec_data *data,
				     const char *buf, size_t count)
{
	u8 baee = 0, btcp = 0, bscp = 0;
	unsigned int val;
	int ret;

	if (!data)
		return -ENODEV;
	if (!clevo_params.battery_write)
		return -EPERM;
	if (kstrtouint(buf, 10, &val))
		return -EINVAL;
	if (val > CLEVO_BAT_START_MAX) {
		dev_warn(data->dev,
			 "battery: start threshold must be 0..%u%%\n",
			 CLEVO_BAT_START_MAX);
		return -EINVAL;
	}

	mutex_lock(&data->state_lock);
	ret = clevo_bat_read(data, &baee, &btcp, &bscp);
	if (!ret) {
		clevo_bat_normalize(&btcp, &bscp);
		if (val >= btcp) {
			dev_warn(data->dev,
				 "battery: start threshold (%u) must be < end (%u)\n",
				 val, btcp);
			ret = -EINVAL;
		} else {
			ret = clevo_bat_commit(data, btcp, (u8)val, baee, "start");
		}
	}
	mutex_unlock(&data->state_lock);

	return ret ? ret : (ssize_t)count;
}

/* --- hwmon attribute wrappers (dev_get_drvdata == clevo_ec_data) --- */

static ssize_t hwmon_end_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	return clevo_bat_show_end(dev_get_drvdata(dev), buf);
}

static ssize_t hwmon_end_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	return clevo_bat_store_end(dev_get_drvdata(dev), buf, count);
}

static ssize_t hwmon_start_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	return clevo_bat_show_start(dev_get_drvdata(dev), buf);
}

static ssize_t hwmon_start_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	return clevo_bat_store_start(dev_get_drvdata(dev), buf, count);
}

static struct device_attribute dev_attr_hwmon_bat_end =
	__ATTR(charge_control_end_threshold, 0644, hwmon_end_show, hwmon_end_store);
static struct device_attribute dev_attr_hwmon_bat_start =
	__ATTR(charge_control_start_threshold, 0644, hwmon_start_show, hwmon_start_store);

static struct attribute *clevo_bat_hwmon_attrs[] = {
	&dev_attr_hwmon_bat_start.attr,
	&dev_attr_hwmon_bat_end.attr,
	NULL,
};

static umode_t clevo_bat_is_visible(struct kobject *kobj,
				    struct attribute *attr, int idx)
{
	return clevo_params.battery_write ? 0644 : 0444;
}

const struct attribute_group clevo_bat_hwmon_group = {
	.is_visible	= clevo_bat_is_visible,
	.attrs		= clevo_bat_hwmon_attrs,
};

/* --- power_supply (BAT*) attribute wrappers --- */

static ssize_t psy_end_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	return clevo_bat_show_end(clevo_bat_ctx, buf);
}

static ssize_t psy_end_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	return clevo_bat_store_end(clevo_bat_ctx, buf, count);
}

static ssize_t psy_start_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	return clevo_bat_show_start(clevo_bat_ctx, buf);
}

static ssize_t psy_start_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	return clevo_bat_store_start(clevo_bat_ctx, buf, count);
}

static struct device_attribute dev_attr_psy_bat_end =
	__ATTR(charge_control_end_threshold, 0644, psy_end_show, psy_end_store);
static struct device_attribute dev_attr_psy_bat_start =
	__ATTR(charge_control_start_threshold, 0644, psy_start_show, psy_start_store);

static struct attribute *clevo_bat_psy_attrs[] = {
	&dev_attr_psy_bat_start.attr,
	&dev_attr_psy_bat_end.attr,
	NULL,
};

static const struct attribute_group clevo_bat_psy_group = {
	.is_visible	= clevo_bat_is_visible,
	.attrs		= clevo_bat_psy_attrs,
};

static const struct attribute_group *clevo_bat_psy_groups[] = {
	&clevo_bat_psy_group,
	NULL,
};

/* --- ACPI battery hook --- */

static int clevo_bat_add(struct power_supply *battery,
			 struct acpi_battery_hook *hook)
{
	struct clevo_ec_data *data =
		container_of(hook, struct clevo_ec_data, bat_hook);
	int ret;

	if (!battery->desc || !battery->desc->name ||
	    strncmp(battery->desc->name, "BAT", 3) != 0)
		return -ENODEV;

	ret = device_add_groups(&battery->dev, clevo_bat_psy_groups);
	if (ret)
		return ret;

	mutex_lock(&data->state_lock);
	data->bat_psy = battery;
	mutex_unlock(&data->state_lock);

	dev_info(data->dev, "battery charge thresholds attached to %s (%s)\n",
		 battery->desc->name,
		 clevo_params.battery_write ? "rw" : "ro");
	return 0;
}

static int clevo_bat_remove(struct power_supply *battery,
			    struct acpi_battery_hook *hook)
{
	struct clevo_ec_data *data =
		container_of(hook, struct clevo_ec_data, bat_hook);

	mutex_lock(&data->state_lock);
	if (data->bat_psy == battery)
		data->bat_psy = NULL;
	mutex_unlock(&data->state_lock);

	device_remove_groups(&battery->dev, clevo_bat_psy_groups);
	return 0;
}

static void clevo_bat_ctx_clear(void *arg)
{
	clevo_bat_ctx = NULL;
}

static void clevo_bat_log_initial(struct clevo_ec_data *data)
{
	u8 baee = 0, btcp = 0, bscp = 0;
	unsigned long long v = 0;
	u8 nb = 0, nt = 0, ns = 0;
	int ret, zr, nr;

	ret = clevo_bat_read(data, &baee, &btcp, &bscp);
	if (ret) {
		dev_warn(data->dev, "battery: initial read failed: %d\n", ret);
		return;
	}

	dev_info(data->dev,
		 "battery: start=%u%% stop=%u%% limit=%s (BAEE=0x%02X)\n",
		 bscp, btcp,
		 (baee & CLEVO_BAT_BAEE_LIMIT) ? "on" : "off",
		 (u8)(baee << 1));

	zr = clevo_acpi_zevt_call(CLEVO_ZEVT_BAT_GET, NULL, &v);
	nr = clevo_bat_read_nvs(data, &nb, &nt, &ns);
	if (!zr && v != ~0ULL && !nr &&
	    ((u8)(v & 0xFF) != nb || (u8)((v >> 8) & 0xFF) != ns ||
	     (u8)((v >> 16) & 0xFF) != nt)) {
		dev_warn(data->dev,
			 "battery: ZEVT 0x77 vs NVS mismatch (ZEVT=%u/%u/%02X NVS=%u/%u/%02X)\n",
			 (u8)((v >> 16) & 0xFF), (u8)((v >> 8) & 0xFF), (u8)(v & 0xFF),
			 nt, ns, nb);
	}
}

int clevo_ec_battery_init(struct clevo_ec_data *data)
{
	int ret;

	clevo_bat_log_initial(data);

	clevo_bat_ctx = data;
	/* Clear clevo_bat_ctx AFTER battery_hook_unregister runs (LIFO) */
	ret = devm_add_action_or_reset(data->dev, clevo_bat_ctx_clear, NULL);
	if (ret)
		return ret;

	data->bat_hook.name = "Clevo EC Battery";
	data->bat_hook.add_battery = clevo_bat_add;
	data->bat_hook.remove_battery = clevo_bat_remove;

	ret = devm_battery_hook_register(data->dev, &data->bat_hook);
	if (ret) {
		dev_warn(data->dev,
			 "battery hook registration failed (%d); hwmon attrs still active\n",
			 ret);
		return ret;
	}
	return 0;
}
