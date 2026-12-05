// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_core.c - Low-level EC MMIO/port IO, FCMD mailbox, OGNS NVS,
 *                   and ACPI ZEVT/AML helpers.
 */

#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/mm.h>
#include <linux/string.h>

#include "clevo_ec.h"

const struct clevo_ec_profile_info clevo_profiles[CLEVO_PROFILE_COUNT] = {
	{ "perf",    "Performance", 2, 39, 43, 47, 51 },
	{ "extreme", "Extreme",     3, 52, 56, 60, 64 },
	{ "quiet",   "Quiet",       0, 65, 69, 73, 77 },
	{ "office",  "Office",      1, 78, 82, 86, 90 },
};

bool clevo_ec_window_reserved(void)
{
	return region_intersects(CLEVO_EC_RAM_BASE, CLEVO_EC_RAM_SIZE,
				 IORESOURCE_SYSTEM_RAM, IORES_DESC_NONE)
	       != REGION_INTERSECTS;
}

u8 clevo_ec_read8(const struct clevo_ec_data *data, u16 off)
{
	if (WARN_ON_ONCE(off >= CLEVO_EC_RAM_SIZE))
		return 0;
	return readb(data->ec_base + off);
}

void clevo_ec_write8(const struct clevo_ec_data *data, u16 off, u8 val)
{
	if (WARN_ON_ONCE(off >= CLEVO_EC_RAM_SIZE))
		return;
	writeb(val, data->ec_base + off);
}

/*
 * Tear-protected 16-bit reads split into byte accesses (DSDT Field is ByteAcc).
 * Retries up to 8 times until two consecutive reads match.
 */
u16 clevo_ec_read16_be(const struct clevo_ec_data *data, u16 off)
{
	u16 a = 0, b = 0;
	int i;

	if (WARN_ON_ONCE((u32)off + 1 >= CLEVO_EC_RAM_SIZE))
		return 0;

	for (i = 0; i < 8; i++) {
		u8 hi = readb(data->ec_base + off);
		u8 lo = readb(data->ec_base + off + 1);

		a = ((u16)hi << 8) | lo;

		hi = readb(data->ec_base + off);
		lo = readb(data->ec_base + off + 1);
		b = ((u16)hi << 8) | lo;

		if (a == b)
			return a;
	}
	return b;
}

u16 clevo_ec_read16_le(const struct clevo_ec_data *data, u16 off)
{
	u16 a = 0, b = 0;
	int i;

	if (WARN_ON_ONCE((u32)off + 1 >= CLEVO_EC_RAM_SIZE))
		return 0;

	for (i = 0; i < 8; i++) {
		u8 lo = readb(data->ec_base + off);
		u8 hi = readb(data->ec_base + off + 1);

		a = (u16)lo | ((u16)hi << 8);

		lo = readb(data->ec_base + off);
		hi = readb(data->ec_base + off + 1);
		b = (u16)lo | ((u16)hi << 8);

		if (a == b)
			return a;
	}
	return b;
}

void clevo_ec_write16_le(const struct clevo_ec_data *data, u16 off, u16 val)
{
	if (WARN_ON_ONCE((u32)off + 1 >= CLEVO_EC_RAM_SIZE))
		return;
	writeb((u8)(val & 0xFF), data->ec_base + off);
	writeb((u8)(val >> 8), data->ec_base + off + 1);
}

bool clevo_ec_is_flashing(const struct clevo_ec_data *data)
{
	return !!(clevo_ec_read8(data, EC_FLSH) & EC_FLSH_BIT);
}

/*
 * Replicates DSDT \_SB.PCI0.LPC0.EC.ECMD() timing via ACPI EC port space
 * (0xF8-0xFD), inheriting acpi_ec serialization against AML accesses.
 */
int clevo_ec_cmd(struct clevo_ec_data *data, u8 len, u8 flags, u8 cmd,
		 u8 fdat, u8 fbuf, u8 fbf1, u8 fbf2, u8 fbf3, u8 resp[6])
{
	int i, ret = 0;
	u8 s = 0;

	if (len < 1 || len > 6)
		return -EINVAL;

	mutex_lock(&data->ec_lock);

	/* 1) Wait for EC mailbox idle (match vendor behavior: warn & proceed on pre-busy) */
	for (i = 0; i < CLEVO_EC_CMD_TIMEOUT_MS; i++) {
		if (ec_read(EC_FCMD, &s)) {
			ret = -ENODEV;
			goto out;
		}
		if (!s)
			break;
		usleep_range(900, 1100);
	}
	if (i == CLEVO_EC_CMD_TIMEOUT_MS)
		dev_warn(data->dev,
			 "FCMD=0x%02X not cleared within %dms; proceeding\n",
			 s, CLEVO_EC_CMD_TIMEOUT_MS);

	/* 2) Refuse all commands during EC firmware flashing */
	if (clevo_ec_is_flashing(data)) {
		ret = -EBUSY;
		goto out;
	}

	/* 3) Write payload bytes then command trigger, checking every write */
	if (len >= 2 && ec_write(EC_FDAT, fdat)) {
		ret = -EIO;
		goto out;
	}
	if (len >= 3 && ec_write(EC_FBUF, fbuf)) {
		ret = -EIO;
		goto out;
	}
	if (len >= 4 && ec_write(EC_FBF1, fbf1)) {
		ret = -EIO;
		goto out;
	}
	if (len >= 5 && ec_write(EC_FBF2, fbf2)) {
		ret = -EIO;
		goto out;
	}
	if (len >= 6 && ec_write(EC_FBF3, fbf3)) {
		ret = -EIO;
		goto out;
	}
	if (ec_write(EC_FCMD, cmd)) {
		ret = -EIO;
		goto out;
	}

	/* 4) Wait for EC to clear FCMD (command complete) */
	for (i = 0; i < CLEVO_EC_CMD_TIMEOUT_MS; i++) {
		u8 v = 0;

		if (ec_read(EC_FCMD, &v)) {
			ret = -ENODEV;
			goto out;
		}
		if (!v)
			break;
		usleep_range(900, 1100);
	}
	if (i == CLEVO_EC_CMD_TIMEOUT_MS) {
		ret = -EBUSY;
		goto out;
	}

	/* 5) Optional post-command stall + 6-byte response readback */
	if (flags & 0x7F)
		udelay(flags & 0x7F);

	if ((flags & 0x80) && resp) {
		int k;

		for (k = 0; k < 6; k++) {
			u8 v = 0;

			if (ec_read(EC_FCMD + k, &v)) {
				ret = -ENODEV;
				goto out;
			}
			resp[k] = v;
		}
	}

out:
	mutex_unlock(&data->ec_lock);
	return ret;
}

int clevo_ec_fn_max_state(struct clevo_ec_data *data)
{
	u8 r[6] = { 0 };
	int ret;

	ret = clevo_ec_cmd(data, 2, 0x80, EC_CMD_READ_INDEX, 0xA2,
			   0, 0, 0, 0, r);
	if (ret)
		return ret;
	return r[1] & 0x01;
}

int clevo_ec_set_fan_duty(struct clevo_ec_data *data, int channel, u8 duty)
{
	return clevo_ec_cmd(data, 3, 0, EC_CMD_FAN_DUTY,
			    (u8)(channel + 1), duty, 0, 0, 0, NULL);
}

int clevo_ec_set_fan_auto(struct clevo_ec_data *data, int channel)
{
	return clevo_ec_cmd(data, 3, 0, EC_CMD_FAN_DUTY,
			    EC_FAN_AUTO_MARK, (u8)(channel + 1), 0, 0, 0, NULL);
}

int clevo_ec_set_fan_manual_legacy(struct clevo_ec_data *data, bool manual)
{
	return clevo_ec_cmd(data, 3, 0, EC_CMD_FAN_MANUAL,
			    0x02, manual ? 1 : 0, 0, 0, 0, NULL);
}

/* --- OGNS ACPI NVS helpers (mapped once at probe) --- */

u8 clevo_ogns_read8(const struct clevo_ec_data *data, u16 off)
{
	if (!data->ogns_base || WARN_ON_ONCE(off >= CLEVO_OGNS_SIZE))
		return 0;
	return readb(data->ogns_base + off);
}

u16 clevo_ogns_read16(const struct clevo_ec_data *data, u16 off)
{
	if (!data->ogns_base || WARN_ON_ONCE((u32)off + 1 >= CLEVO_OGNS_SIZE))
		return 0;
	return (u16)readb(data->ogns_base + off) |
	       ((u16)readb(data->ogns_base + off + 1) << 8);
}

u32 clevo_ogns_read32(const struct clevo_ec_data *data, u16 off)
{
	if (!data->ogns_base || WARN_ON_ONCE((u32)off + 3 >= CLEVO_OGNS_SIZE))
		return 0;
	return (u32)readb(data->ogns_base + off) |
	       ((u32)readb(data->ogns_base + off + 1) << 8) |
	       ((u32)readb(data->ogns_base + off + 2) << 16) |
	       ((u32)readb(data->ogns_base + off + 3) << 24);
}

void clevo_ogns_write8(const struct clevo_ec_data *data, u16 off, u8 val)
{
	if (!data->ogns_base || WARN_ON_ONCE(off >= CLEVO_OGNS_SIZE))
		return;
	writeb(val, data->ogns_base + off);
}

void clevo_ogns_write32(const struct clevo_ec_data *data, u16 off, u32 val)
{
	if (!data->ogns_base || WARN_ON_ONCE((u32)off + 3 >= CLEVO_OGNS_SIZE))
		return;
	writeb((u8)(val & 0xFF), data->ogns_base + off);
	writeb((u8)((val >> 8) & 0xFF), data->ogns_base + off + 1);
	writeb((u8)((val >> 16) & 0xFF), data->ogns_base + off + 2);
	writeb((u8)((val >> 24) & 0xFF), data->ogns_base + off + 3);
}

/* --- ACPI ZEVT / AML helpers --- */

int clevo_acpi_zevt_call(u8 func, const u8 payload[4], unsigned long long *ret_val)
{
	struct acpi_object_list args;
	union acpi_object arg[3], elem[1], buf;
	u8 tmp[4] = { 0, 0, 0, 0 };
	acpi_handle h;
	acpi_status st;

	if (ACPI_FAILURE(acpi_get_handle(NULL, CLEVO_ACPI_ZEVT_PATH, &h)))
		return -ENODEV;

	if (payload)
		memcpy(tmp, payload, sizeof(tmp));

	buf.type = ACPI_TYPE_BUFFER;
	buf.buffer.length = sizeof(tmp);
	buf.buffer.pointer = tmp;
	elem[0] = buf;

	memset(arg, 0, sizeof(arg));
	arg[0].type = ACPI_TYPE_INTEGER;
	arg[0].integer.value = 1;
	arg[1].type = ACPI_TYPE_INTEGER;
	arg[1].integer.value = func;
	arg[2].type = ACPI_TYPE_PACKAGE;
	arg[2].package.count = 1;
	arg[2].package.elements = elem;

	args.count = 3;
	args.pointer = arg;

	if (ret_val)
		st = acpi_evaluate_integer(h, NULL, &args, ret_val);
	else
		st = acpi_evaluate_object(h, NULL, &args, NULL);

	return ACPI_FAILURE(st) ? -EIO : 0;
}

int clevo_acpi_read_int(const char *path)
{
	unsigned long long v = 0;
	acpi_handle h;

	if (ACPI_FAILURE(acpi_get_handle(NULL, (char *)path, &h)))
		return -ENODEV;
	if (ACPI_FAILURE(acpi_evaluate_integer(h, NULL, NULL, &v)))
		return -EIO;
	return (int)v;
}

int clevo_acpi_read_ccmo(void)
{
	int v = clevo_acpi_read_int(CLEVO_ACPI_CCMO_PATH);

	return v < 0 ? v : (v & 0x0F);
}

int clevo_acpi_eval_dd25(struct device *dev)
{
	acpi_handle h;
	acpi_status st;

	if (ACPI_FAILURE(acpi_get_handle(NULL, CLEVO_ACPI_DD25_PATH, &h))) {
		dev_warn(dev, "ACPI method %s not found\n", CLEVO_ACPI_DD25_PATH);
		return -ENODEV;
	}

	st = acpi_evaluate_object(h, NULL, NULL, NULL);
	if (ACPI_FAILURE(st)) {
		dev_warn(dev, "%s failed: %s\n",
			 CLEVO_ACPI_DD25_PATH, acpi_format_exception(st));
		return -EIO;
	}
	return 0;
}

/* --- Profile lookup & 16-bit power cap mirror reconstruction --- */

int clevo_profile_index_by_name(const char *name)
{
	int i;

	for (i = 0; i < CLEVO_PROFILE_COUNT; i++)
		if (!strcmp(name, clevo_profiles[i].name))
			return i;
	return -1;
}

int clevo_profile_index_by_ccmo(unsigned int ccmo)
{
	int i;

	for (i = 0; i < CLEVO_PROFILE_COUNT; i++)
		if (clevo_profiles[i].ccmo == (ccmo & 0x0F))
			return i;
	return -1;
}

int clevo_profile_index_by_alias(const char *name)
{
	if (!strcmp(name, "performance") || !strcmp(name, "high") ||
	    !strcmp(name, "max") || !strcmp(name, "turbo") ||
	    !strcmp(name, "gaming"))
		return clevo_profile_index_by_name("perf");

	if (!strcmp(name, "balanced") || !strcmp(name, "normal") ||
	    !strcmp(name, "standard"))
		return clevo_profile_index_by_name("office");

	if (!strcmp(name, "power-saver") || !strcmp(name, "powersave") ||
	    !strcmp(name, "low-power") || !strcmp(name, "silent") ||
	    !strcmp(name, "eco"))
		return clevo_profile_index_by_name("quiet");

	if (!strcmp(name, "max-fan") || !strcmp(name, "gear3") ||
	    !strcmp(name, "mode3") || !strcmp(name, "vendor4"))
		return clevo_profile_index_by_name("extreme");

	return -1;
}

/*
 * Reconstruct the true 32-bit mW cap when the 16-bit EC PL1T/PL2T mirror wraps
 * (e.g. office 96000 -> 30464, perf 120000 -> 54464).
 */
u32 clevo_ec_power_cap_mw(const struct clevo_ec_data *data, int channel, u16 mirror)
{
	int ccmo, idx;
	u32 v;

	if (!data->ogns_base)
		return mirror;

	ccmo = clevo_acpi_read_ccmo();
	if (ccmo < 0)
		return mirror;

	idx = clevo_profile_index_by_ccmo((unsigned int)ccmo);
	if (idx < 0)
		return mirror;

	v = clevo_ogns_read32(data, channel == 0 ? clevo_profiles[idx].fpt
						 : clevo_profiles[idx].lpt);
	if (v > U16_MAX && (u16)v == mirror)
		return v;

	return mirror;
}
