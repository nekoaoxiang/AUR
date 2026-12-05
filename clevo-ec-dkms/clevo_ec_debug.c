// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_debug.c - Optional reverse-engineering & diagnostic sysfs group
 *
 * Hidden by default; enable via module parameter `debug_attrs=1`
 * (or implicitly when `allow_poke=1` or `curve_write=1`).
 */

#include <linux/acpi.h>
#include <linux/device.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include "clevo_ec.h"

static bool clevo_debug_enabled(void)
{
	return clevo_params.debug_attrs || clevo_params.allow_poke ||
	       clevo_params.curve_write;
}

/* --- fans (RO): Register snapshot --- */

static ssize_t fans_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	static const struct { u16 off; const char *nm; } w16[] = {
		{ EC_RPM1, "RPM1" }, { EC_RPM2, "RPM2" },
		{ EC_RPM4, "RPM4" }, { EC_RPM3, "RPM3" },
		{ EC_F1CR, "F1CR" }, { EC_F2CR, "F2CR" },
		{ EC_F3CR, "F3CR" }, { EC_F4CR, "F4CR" },
		{ EC_SF1R, "SF1R" }, { EC_SF2R, "SF2R" },
		{ EC_SF3R, "SF3R" }, { EC_SF4R, "SF4R" },
		{ EC_PPPW, "PPPW" },
	};
	static const struct { u16 off; const char *nm; } w8[] = {
		{ EC_DUT1, "DUT1" }, { EC_DUT2, "DUT2" },
		{ EC_TMP,  "TMP"  }, { EC_FANT, "FANT" },
		{ EC_SKNT, "SKNT" }, { EC_AMBT, "AMBT" },
		{ EC_XFAN, "XFAN" }, { EC_F1IO, "F1IO" },
		{ EC_F2IO, "F2IO" }, { EC_F3IO, "F3IO" },
		{ EC_F4IO, "F4IO" }, { EC_F1ID, "F1ID" },
		{ EC_F2ID, "F2ID" }, { EC_F3ID, "F3ID" },
		{ EC_F4ID, "F4ID" }, { EC_KBNS, "KBNS" },
		{ EC_FANC, "FANC" }, { EC_KBLD, "KBLD" },
		{ EC_ECKS, "ECKS" }, { EC_OEM4, "OEM4" },
	};
	u8 p[6] = { 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE };
	int n = 0, i;

	n += sysfs_emit_at(buf, n, "== 16-bit registers (LE / BE) ==\n");
	for (i = 0; i < ARRAY_SIZE(w16); i++) {
		u8 b0 = clevo_ec_read8(data, w16[i].off);
		u8 b1 = clevo_ec_read8(data, w16[i].off + 1);
		u16 le = (u16)b0 | ((u16)b1 << 8);
		u16 be = ((u16)b0 << 8) | b1;

		n += sysfs_emit_at(buf, n,
			"  %-5s @0x%03X  LE=%6u (0x%04X)  BE=%6u  raw=%02X %02X\n",
			w16[i].nm, w16[i].off, le, le, be, b0, b1);
	}

	n += sysfs_emit_at(buf, n, "\n== 8-bit registers ==\n");
	for (i = 0; i < ARRAY_SIZE(w8); i++) {
		u8 v = clevo_ec_read8(data, w8[i].off);

		n += sysfs_emit_at(buf, n, "  %-5s @0x%03X = %3u (0x%02X)\n",
				   w8[i].nm, w8[i].off, v, v);
	}

	for (i = 0; i < 6; i++)
		ec_read(EC_FCMD + i, &p[i]);

	n += sysfs_emit_at(buf, n,
		"\n== EC mailbox (0xF8..0xFD) ==\n"
		"  port ec_read = %02X %02X %02X %02X %02X %02X\n"
		"  mem  readb   = %02X %02X %02X %02X %02X %02X\n",
		p[0], p[1], p[2], p[3], p[4], p[5],
		clevo_ec_read8(data, EC_FCMD), clevo_ec_read8(data, EC_FDAT),
		clevo_ec_read8(data, EC_FBUF), clevo_ec_read8(data, EC_FBF1),
		clevo_ec_read8(data, EC_FBF2), clevo_ec_read8(data, EC_FBF3));

	n += sysfs_emit_at(buf, n, "\n== Vendor curve table (P?F?/P?D?) ==\n");
	for (i = 0; i < CLEVO_CURVE_FANS; i++) {
		u16 f = EC_P1F1 + i * 0x0E;
		u16 g = EC_P1D1 + i * 0x0E;

		n += sysfs_emit_at(buf, n,
			"  fan%d: T=%3u %3u %3u %3u  D=%3u %3u %3u %3u\n", i + 1,
			clevo_ec_read8(data, f + 0), clevo_ec_read8(data, f + 1),
			clevo_ec_read8(data, f + 2), clevo_ec_read8(data, f + 3),
			clevo_ec_read8(data, g + 0), clevo_ec_read8(data, g + 1),
			clevo_ec_read8(data, g + 2), clevo_ec_read8(data, g + 3));
	}
	return n;
}
static DEVICE_ATTR_RO(fans);

/* --- dump (RO): Text hex dump of EC RAM 0x000-0x2FF --- */

static ssize_t dump_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	int n = 0, i, j;

	n += sysfs_emit_at(buf, n, "EC RAM 0x000-0x2FF:\n");
	for (i = 0; i < 0x300; i += 16) {
		n += sysfs_emit_at(buf, n, "%03X:", i);
		for (j = 0; j < 16; j++)
			n += sysfs_emit_at(buf, n, " %02X",
					   clevo_ec_read8(data, i + j));
		n += sysfs_emit_at(buf, n, "\n");
		if (n > PAGE_SIZE - 128)
			break;
	}
	return n;
}
static DEVICE_ATTR_RO(dump);

/* --- raw (RO binary): Full 4096-byte EC RAM window --- */

static ssize_t raw_read(struct file *filp, struct kobject *kobj,
			const struct bin_attribute *attr, char *buf,
			loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	size_t i;

	if (off >= CLEVO_EC_RAM_SIZE)
		return 0;
	if (off + count > CLEVO_EC_RAM_SIZE)
		count = CLEVO_EC_RAM_SIZE - off;

	for (i = 0; i < count; i++)
		buf[i] = clevo_ec_read8(data, (u16)(off + i));

	return count;
}

static const struct bin_attribute dev_attr_raw = {
	.attr = { .name = "raw", .mode = 0444 },
	.read = raw_read,
	.size = CLEVO_EC_RAM_SIZE,
};

/* --- mailbox_test (0400, requires allow_poke=1, properly locked) --- */

static ssize_t mailbox_test_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	u8 orig, probe, v_port = 0xEE, v_mem;
	int ret;

	if (!clevo_params.allow_poke)
		return -EPERM;

	mutex_lock(&data->ec_lock);
	if (clevo_ec_is_flashing(data)) {
		mutex_unlock(&data->ec_lock);
		return -EBUSY;
	}

	orig = clevo_ec_read8(data, EC_FDAT);
	probe = orig ^ 0x5A;
	clevo_ec_write8(data, EC_FDAT, probe);
	ret = ec_read(EC_FDAT, &v_port);
	v_mem = clevo_ec_read8(data, EC_FDAT);
	clevo_ec_write8(data, EC_FDAT, orig);
	mutex_unlock(&data->ec_lock);

	return sysfs_emit(buf,
		"FDAT(0xF9): orig=0x%02X probe=0x%02X port=0x%02X(ret=%d) mem=0x%02X -> %s\n",
		orig, probe, v_port, ret, v_mem,
		(ret == 0 && v_port == probe) ? "SAME_REGISTER" : "DIFFERENT");
}
static struct device_attribute dev_attr_mailbox_test =
	__ATTR(mailbox_test, 0400, mailbox_test_show, NULL);

/* --- poke (WO): Whitelisted EC RAM byte write (never touches 0x072..0x090) --- */

static bool clevo_poke_allowed(unsigned int off)
{
	if (off >= CLEVO_EC_FORBIDDEN_START && off <= CLEVO_EC_FORBIDDEN_END)
		return false;
	if (off == EC_DUT1 || off == EC_DUT2 || off == EC_XFAN)
		return true;
	if (off == EC_WINF || off == EC_ECKS)
		return true;
	if (off == EC_KBLD || off == EC_KBNS || off == EC_FANC)
		return true;
	if (off >= EC_KLCR && off <= EC_KRCR_B)
		return true;
	if (off >= EC_P1F1 && off <= 0x2B5)
		return true;
	if (off >= EC_FANB && off <= 0x26F)
		return true;
	return false;
}

static ssize_t poke_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	unsigned int off, val;

	if (!clevo_params.allow_poke) {
		dev_warn(data->dev, "poke disabled: load with allow_poke=1\n");
		return -EPERM;
	}
	if (sscanf(buf, "%x %x", &off, &val) != 2)
		return -EINVAL;
	if (off >= CLEVO_EC_RAM_SIZE || val > 0xFF)
		return -EINVAL;
	if (!clevo_poke_allowed(off)) {
		dev_warn(data->dev, "poke 0x%03X blocked by whitelist\n", off);
		return -EPERM;
	}

	mutex_lock(&data->ec_lock);
	if (clevo_ec_is_flashing(data)) {
		mutex_unlock(&data->ec_lock);
		return -EBUSY;
	}
	clevo_ec_write8(data, (u16)off, (u8)val);
	mutex_unlock(&data->ec_lock);

	dev_info(data->dev, "poke 0x%03X <- 0x%02X (readback 0x%02X)\n",
		 off, val, clevo_ec_read8(data, (u16)off));
	return count;
}
static DEVICE_ATTR_WO(poke);

/* --- cmdscan (RO): Read-only FCMD query scan --- */

struct clevo_cmd_probe {
	u8 cmd, fdat, fbuf, len, flags;
	const char *note;
};

static const struct clevo_cmd_probe clevo_cmdscan[] = {
	{ EC_CMD_READ_INFO,  0x00, 0, 2, 0x80, "C0/00 DEVT DE0C/DE0B/DE0A" },
	{ EC_CMD_READ_INFO,  0x01, 0, 2, 0x80, "C0/01 DEVT DE0D/DE0E/DE0F" },
	{ EC_CMD_READ_INFO,  0x02, 0, 2, 0x80, "C0/02 DEVT DE08" },
	{ EC_CMD_READ_INFO,  0x03, 0, 2, 0x80, "C0/03 DEVT DE07/DE09" },
	{ EC_CMD_READ_INFO,  0x04, 0, 2, 0x80, "C0/04 DEVT DE01" },
	{ EC_CMD_READ_INFO,  0x05, 0, 2, 0x80, "C0/05 DEVT DE02" },
	{ EC_CMD_READ_INFO,  0x06, 0, 2, 0x80, "C0/06 DEVT DE04" },
	{ EC_CMD_READ_INFO,  0x07, 0, 2, 0x80, "C0/07 DEVT DE03" },
	{ EC_CMD_READ_INFO,  0x08, 0, 2, 0x80, "C0/08 DEVT DE05" },
	{ EC_CMD_READ_INFO,  0x0C, 0, 2, 0x80, "C0/0C DEVT W022..W025" },
	{ EC_CMD_READ_INFO,  0x7D, 0, 2, 0x80, "C0/7D DEVT W027/W028" },
	{ EC_CMD_READ_INFO,  0x7E, 0, 2, 0x80, "C0/7E DEVT W029" },
	{ EC_CMD_READ_INFO,  0x7F, 0, 2, 0x80, "C0/7F EEVT EE32" },
	{ EC_CMD_READ_INDEX, 0xA1, 0, 2, 0x80, "B8/A1 DMI" },
	{ EC_CMD_READ_INDEX, 0xA2, 0, 2, 0x80, "B8/A2 ZEVT 0x61 caps/Fn+1" },
	{ EC_CMD_READ_INDEX, 0xA3, 0, 2, 0x80, "B8/A3 DMI" },
	{ EC_CMD_READ_INDEX, 0xA4, 0, 2, 0x80, "B8/A4 DMI" },
	{ EC_CMD_READ_INDEX, 0xA5, 0, 2, 0x80, "B8/A5 DMI" },
	{ EC_CMD_READ_INDEX, 0xA6, 0, 2, 0x80, "B8/A6 DMI" },
	{ EC_CMD_READ_INDEX, 0xC2, 0, 2, 0x80, "B8/C2 ZEVT 0x79/0x1E" },
	{ EC_CMD_READ_INDEX, 0xC3, 0, 2, 0x80, "B8/C3 ZEVT 0x79/0x1E" },
	{ 0xD7,              0x00, 0, 2, 0x80, "D7/00 DEVT W017" },
	{ 0xDD,              0x06, 0, 2, 0x80, "DD/06 display link" },
	{ 0xDD,              0x01, 0x01, 3, 0x80, "DD/01 panel brightness" },
};

static ssize_t cmdscan_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	int n = 0, i, k;

	n += sysfs_emit_at(buf, n, "# Read-only FCMD query scan (flags=0x80)\n");
	for (i = 0; i < (int)ARRAY_SIZE(clevo_cmdscan); i++) {
		const struct clevo_cmd_probe *c = &clevo_cmdscan[i];
		u8 r[6] = { 0 };
		int ret;

		ret = clevo_ec_cmd(data, c->len, c->flags, c->cmd,
				   c->fdat, c->fbuf, 0, 0, 0, r);
		if (ret) {
			n += sysfs_emit_at(buf, n, "cmd=%02X idx=%02X -> ERR %d\n",
					   c->cmd, c->fdat, ret);
			continue;
		}
		n += sysfs_emit_at(buf, n, "cmd=%02X idx=%02X :", c->cmd, c->fdat);
		for (k = 0; k < 6; k++)
			n += sysfs_emit_at(buf, n, " %02X", r[k]);
		n += sysfs_emit_at(buf, n, "   [%s]\n", c->note);
		if (n > PAGE_SIZE - 128)
			break;
	}
	return n;
}
static DEVICE_ATTR_RO(cmdscan);

/* --- rgb (WO): Raw RGB / slot test interface (requires allow_poke=1) --- */

static ssize_t rgb_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	char op[16] = { 0 };
	unsigned int zone = 0, r = 0, g = 0, b = 0;
	int ret;

	if (!clevo_params.allow_poke)
		return -EPERM;
	if (sscanf(buf, "%15s", op) != 1)
		return -EINVAL;

	if (!strcmp(op, "bright")) {
		if (sscanf(buf, "%*s %u", &zone) != 1 || zone > 255)
			return -EINVAL;
		ret = clevo_ec_cmd(data, 3, 0, EC_CMD_KB_LED,
				   0x02, (u8)zone, 0, 0, 0, NULL);
		return ret ? ret : (ssize_t)count;
	}

	if (!strcmp(op, "on") || !strcmp(op, "off")) {
		u8 fdat = (op[1] == 'n') ? 0x0D : 0x0E;

		ret = clevo_ec_cmd(data, 2, 0, EC_CMD_KB_LED,
				   fdat, 0, 0, 0, 0, NULL);
		return ret ? ret : (ssize_t)count;
	}

	if (!strcmp(op, "slots")) {
		unsigned int a = 0, bb = 0, c = 0, z = 0;
		int parsed = sscanf(buf, "%*s %u %u %u %u", &a, &bb, &c, &z);

		if (parsed < 3 || a > 255 || bb > 255 || c > 255 || z > 2)
			return -EINVAL;
		ret = clevo_ec_cmd(data, 5, 0, EC_CMD_KB_COLOR,
				   (u8)(z + EC_KB_ZONE_BASE),
				   (u8)a, (u8)bb, (u8)c, 0, NULL);
		return ret ? ret : (ssize_t)count;
	}

	if (sscanf(buf, "%u %u %u %u", &zone, &r, &g, &b) != 4)
		return -EINVAL;
	if (zone > 2 || r > 255 || g > 255 || b > 255)
		return -EINVAL;

	ret = clevo_ec_cmd(data, 5, 0, EC_CMD_KB_COLOR,
			   (u8)(zone + EC_KB_ZONE_BASE),
			   (u8)b, (u8)r, (u8)g, 0, NULL);
	return ret ? ret : (ssize_t)count;
}
static DEVICE_ATTR_WO(rgb);

/* --- fan_curve (RW): Vendor 4-point curve table (inert on this firmware) --- */

static const u16 curve_temp_off[CLEVO_CURVE_FANS] = { EC_P1F1, EC_P1F2, EC_P1F3 };
static const u16 curve_duty_off[CLEVO_CURVE_FANS] = { EC_P1D1, EC_P1D2, EC_P1D3 };

static ssize_t fan_curve_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	int f, i, n = 0;

	for (f = 0; f < CLEVO_CURVE_FANS; f++) {
		n += sysfs_emit_at(buf, n, "fan%d", f + 1);
		for (i = 0; i < CLEVO_CURVE_POINTS; i++)
			n += sysfs_emit_at(buf, n, " %u",
					   clevo_ec_read8(data, curve_temp_off[f] + i));
		for (i = 0; i < CLEVO_CURVE_POINTS; i++)
			n += sysfs_emit_at(buf, n, " %u",
					   clevo_ec_read8(data, curve_duty_off[f] + i));
		n += sysfs_emit_at(buf, n, "\n");
	}
	return n;
}

static ssize_t fan_curve_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	unsigned int fan, t[CLEVO_CURVE_POINTS], du[CLEVO_CURVE_POINTS];
	int i, ret;

	if (!clevo_params.curve_write)
		return -EPERM;

	dev_warn(data->dev,
		 "fan_curve: note that this EC firmware ignores P1F1..P4D3; use pwm* to control fans\n");

	if (sysfs_streq(buf, "max")) {
		mutex_lock(&data->ec_lock);
		if (clevo_ec_is_flashing(data)) {
			mutex_unlock(&data->ec_lock);
			return -EBUSY;
		}
		for (fan = 0; fan < CLEVO_CURVE_FANS; fan++)
			for (i = 0; i < CLEVO_CURVE_POINTS; i++)
				clevo_ec_write8(data, curve_duty_off[fan] + i,
						(u8)clevo_params.pwm_ec_max);
		mutex_unlock(&data->ec_lock);
		return count;
	}

	ret = sscanf(buf, "%u %u %u %u %u %u %u %u %u",
		     &fan, &t[0], &t[1], &t[2], &t[3],
		     &du[0], &du[1], &du[2], &du[3]);
	if (ret != 1 + 2 * CLEVO_CURVE_POINTS)
		return -EINVAL;
	if (fan < 1 || fan > CLEVO_CURVE_FANS)
		return -EINVAL;
	for (i = 0; i < CLEVO_CURVE_POINTS; i++) {
		if (t[i] > 255 || du[i] > 255)
			return -EINVAL;
		if (i && t[i] < t[i - 1])
			return -EINVAL;
	}

	mutex_lock(&data->ec_lock);
	if (clevo_ec_is_flashing(data)) {
		mutex_unlock(&data->ec_lock);
		return -EBUSY;
	}
	for (i = 0; i < CLEVO_CURVE_POINTS; i++) {
		clevo_ec_write8(data, curve_temp_off[fan - 1] + i, (u8)t[i]);
		clevo_ec_write8(data, curve_duty_off[fan - 1] + i, (u8)du[i]);
	}
	mutex_unlock(&data->ec_lock);
	return count;
}
static DEVICE_ATTR_RW(fan_curve);

/* --- raw_cmd (RW): Direct FCMD mailbox (cmd >= 0xB0, allow_poke=1) --- */

static ssize_t raw_cmd_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	unsigned int v[7] = { 0 };
	u8 resp[6] = { 0 };
	u8 len, flags;
	int n, i, ret;

	if (!clevo_params.allow_poke)
		return -EPERM;

	n = sscanf(buf, "%x %x %x %x %x %x %x",
		   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
	if (n < 1)
		return -EINVAL;
	for (i = 0; i < n; i++)
		if (v[i] > 0xFF)
			return -EINVAL;
	if (v[0] < 0xB0) {
		dev_warn(data->dev, "raw_cmd: only cmd >= 0xB0 allowed (got 0x%02X)\n", v[0]);
		return -EPERM;
	}

	if (n == 7) {
		len = 6;
		flags = (u8)v[6];
	} else {
		len = (u8)n;
		flags = 0;
	}

	ret = clevo_ec_cmd(data, len, flags, (u8)v[0], (u8)v[1], (u8)v[2],
			   (u8)v[3], (u8)v[4], (u8)v[5], resp);

	mutex_lock(&data->state_lock);
	for (i = 0; i < 7; i++)
		data->raw_cmd_echo[i] = (u8)v[i];
	memcpy(data->raw_cmd_resp, resp, sizeof(resp));
	data->raw_cmd_ret = ret;
	mutex_unlock(&data->state_lock);

	return count;
}

static ssize_t raw_cmd_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	u8 echo[7], resp[6];
	int ret;

	mutex_lock(&data->state_lock);
	memcpy(echo, data->raw_cmd_echo, sizeof(echo));
	memcpy(resp, data->raw_cmd_resp, sizeof(resp));
	ret = data->raw_cmd_ret;
	mutex_unlock(&data->state_lock);

	return sysfs_emit(buf,
		"cmd:  %02X %02X %02X %02X %02X %02X flags=%02X -> %d\n"
		"resp: %02X %02X %02X %02X %02X %02X\n",
		echo[0], echo[1], echo[2], echo[3], echo[4], echo[5], echo[6], ret,
		resp[0], resp[1], resp[2], resp[3], resp[4], resp[5]);
}
static DEVICE_ATTR_RW(raw_cmd);

/* --- Group visibility --- */

static umode_t clevo_debug_is_visible(struct kobject *kobj,
				      struct attribute *attr, int idx)
{
	if (!clevo_debug_enabled())
		return 0;
	return attr->mode;
}

static umode_t clevo_debug_bin_is_visible(struct kobject *kobj,
					  const struct bin_attribute *attr,
					  int idx)
{
	if (!clevo_debug_enabled())
		return 0;
	return attr->attr.mode;
}

static struct attribute *clevo_debug_attrs[] = {
	&dev_attr_fans.attr,
	&dev_attr_dump.attr,
	&dev_attr_cmdscan.attr,
	&dev_attr_fan_curve.attr,
	&dev_attr_poke.attr,
	&dev_attr_raw_cmd.attr,
	&dev_attr_rgb.attr,
	&dev_attr_mailbox_test.attr,
	NULL,
};

static const struct bin_attribute *const clevo_debug_bin_attrs[] = {
	&dev_attr_raw,
	NULL,
};

const struct attribute_group clevo_debug_group = {
	.is_visible	= clevo_debug_is_visible,
	.is_bin_visible	= clevo_debug_bin_is_visible,
	.attrs		= clevo_debug_attrs,
	.bin_attrs	= clevo_debug_bin_attrs,
};
