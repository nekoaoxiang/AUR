// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_profile.c - Performance profile, EC power state machine,
 *                      OGNS power tables, and Fn+1 status sysfs attributes.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include "clevo_ec.h"

/* --- fn_max (RO): Fn+1 max-fan hardware toggle --- */

static ssize_t fn_max_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	int v = clevo_ec_fn_max_state(data);

	if (v < 0)
		return v;
	return sysfs_emit(buf, "%d\n", v);
}
static DEVICE_ATTR_RO(fn_max);

/* --- profile (RW): EC performance gear via ZEVT 0x79 / subcmd 0x19 --- */

static ssize_t profile_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	u16 pl1 = clevo_ec_read16_le(data, EC_PL1T);
	u16 pl2 = clevo_ec_read16_le(data, EC_PL2T);
	int ccmo = clevo_acpi_read_ccmo();
	int hit = (ccmo >= 0) ? clevo_profile_index_by_ccmo((unsigned int)ccmo) : -1;
	int i, mirror_hit = -1;
	bool truncated = false;
	int n = 0;

	if (data->ogns_base) {
		for (i = 0; i < CLEVO_PROFILE_COUNT; i++) {
			u32 fpt = clevo_ogns_read32(data, clevo_profiles[i].fpt);
			u32 lpt = clevo_ogns_read32(data, clevo_profiles[i].lpt);

			if (fpt == pl1 && lpt == pl2)
				mirror_hit = i;
			if (hit == i &&
			    ((fpt > U16_MAX && (u16)fpt == pl1) ||
			     (lpt > U16_MAX && (u16)lpt == pl2)))
				truncated = true;
		}
	}
	if (hit < 0)
		hit = mirror_hit;

	/* Line 1 is strictly the canonical profile name for scripts */
	n += sysfs_emit_at(buf, n, "%s\n",
			   hit >= 0 ? clevo_profiles[hit].name : "unknown");
	n += sysfs_emit_at(buf, n, "ccmo=%d pl1t_mw=%u pl2t_mw=%u%s\n",
			   ccmo, pl1, pl2,
			   truncated ? " (16-bit mirror truncated; true values in ogns)" : "");
	if (hit >= 0 && clevo_profiles[hit].ccmo == 3)
		n += sysfs_emit_at(buf, n,
				   "note: extreme(CCMO=3) has lower power caps (45/56/45W) than office\n");
	n += sysfs_emit_at(buf, n, "available: quiet office perf extreme\n");
	return n;
}

static ssize_t profile_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	char name[16] = { 0 };
	unsigned int num;
	u8 payload[4];
	u32 want_fast = 0;
	u16 want_fast16 = 0, before;
	int idx, ret, i;

	if (sscanf(buf, "%15s", name) != 1)
		return -EINVAL;

	idx = clevo_profile_index_by_name(name);
	if (idx < 0)
		idx = clevo_profile_index_by_alias(name);
	if (idx < 0 && kstrtouint(name, 0, &num) == 0 && num <= 3)
		idx = clevo_profile_index_by_ccmo(num);
	if (idx < 0) {
		dev_warn(data->dev,
			 "profile: invalid value '%s' (expected quiet/office/perf/extreme or 0..3)\n",
			 name);
		return -EINVAL;
	}

	if (data->ogns_base) {
		want_fast = clevo_ogns_read32(data, clevo_profiles[idx].fpt);
		want_fast16 = (u16)want_fast;
	}
	before = clevo_ec_read16_le(data, EC_PL1T);

	payload[0] = clevo_profiles[idx].ccmo;
	payload[1] = 0;
	payload[2] = 0;
	payload[3] = CLEVO_ZEVT_PERF_SUB;

	ret = clevo_acpi_zevt_call(CLEVO_ZEVT_PERF_FUNC, payload, NULL);
	if (ret) {
		dev_warn(data->dev, "profile: ZEVT(0x79/0x19, CCMO=%u) failed: %d\n",
			 clevo_profiles[idx].ccmo, ret);
		return ret;
	}

	/* DD25() contains Sleep(0x1E) delays; wait up to 1s for PL1T mirror */
	for (i = 0; i < 20; i++) {
		if (!want_fast16 || clevo_ec_read16_le(data, EC_PL1T) == want_fast16)
			break;
		msleep(50);
	}

	dev_info(data->dev, "profile -> %s (CCMO=%u): PL1T %u -> %u mW (target Fast=%u)\n",
		 clevo_profiles[idx].name, clevo_profiles[idx].ccmo,
		 before, clevo_ec_read16_le(data, EC_PL1T), want_fast);

	if (want_fast16 && clevo_ec_read16_le(data, EC_PL1T) != want_fast16 &&
	    clevo_acpi_read_ccmo() != (int)clevo_profiles[idx].ccmo)
		dev_warn(data->dev,
			 "profile: neither PL1T nor CCMO updated (if already in target gear, use power_reapply)\n");

	return count;
}
static DEVICE_ATTR_RW(profile);

/* --- ec_power (RO): Machine-parseable EC/AML power state machine --- */

static ssize_t ec_power_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	u16 pl1 = clevo_ec_read16_le(data, EC_PL1T);
	u16 pl2 = clevo_ec_read16_le(data, EC_PL2T);
	u8 prc1 = clevo_ec_read8(data, EC_PRC1);
	bool adp = !!(clevo_ec_read8(data, EC_ADP) & EC_ADP_BIT);
	bool pdfg = !!(clevo_ec_read8(data, EC_PDFG) & EC_PDFG_BIT);
	int ccmo = clevo_acpi_read_ccmo();
	int pflg = clevo_acpi_read_int(CLEVO_ACPI_PFLG_PATH);
	int q59a = clevo_acpi_read_int(CLEVO_ACPI_Q59A_PATH);
	int idx = (ccmo >= 0) ? clevo_profile_index_by_ccmo((unsigned int)ccmo) : -1;
	int n = 0;

	n += sysfs_emit_at(buf, n, "profile=%s\n",
			   idx >= 0 ? clevo_profiles[idx].name : "unknown");
	n += sysfs_emit_at(buf, n, "ccmo=%d\n", ccmo);
	n += sysfs_emit_at(buf, n, "pflg=%d\n", pflg);
	n += sysfs_emit_at(buf, n, "q59a=%d\n", q59a);
	n += sysfs_emit_at(buf, n, "adp=%d\n", adp ? 1 : 0);
	n += sysfs_emit_at(buf, n, "pdfg=%d\n", pdfg ? 1 : 0);
	n += sysfs_emit_at(buf, n, "pl1t_mw=%u\n", pl1);
	n += sysfs_emit_at(buf, n, "pl2t_mw=%u\n", pl2);
	n += sysfs_emit_at(buf, n, "prc1=0x%02X\n", prc1);
	return n;
}
static DEVICE_ATTR_RO(ec_power);

/* --- power_reapply (WO): Directly invoke DD25() to re-apply current gear --- */

static ssize_t power_reapply_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	u16 b1 = clevo_ec_read16_le(data, EC_PL1T);
	u16 b2 = clevo_ec_read16_le(data, EC_PL2T);
	bool pdfg = !!(clevo_ec_read8(data, EC_PDFG) & EC_PDFG_BIT);
	int ccmo = clevo_acpi_read_ccmo();
	int ret, i;

	ret = clevo_acpi_eval_dd25(data->dev);
	if (ret)
		return ret;

	for (i = 0; i < 20; i++) {
		if (clevo_ec_read16_le(data, EC_PL1T) != b1)
			break;
		msleep(50);
	}

	dev_info(data->dev,
		 "power_reapply: DD25() done (CCMO=%d PDFG=%d) PL1T %u->%u PL2T %u->%u mW\n",
		 ccmo, pdfg ? 1 : 0,
		 b1, clevo_ec_read16_le(data, EC_PL1T),
		 b2, clevo_ec_read16_le(data, EC_PL2T));

	if (pdfg)
		dev_warn(data->dev,
			 "power_reapply: PDFG=1; DD25() applied %u mW dGPU-priority cap\n",
			 EC_PDFG_STAPM_MW);

	return count;
}
static DEVICE_ATTR_WO(power_reapply);

/* --- ogns (RO): OGNS profile table + PSF0 mux/RTD3 flag --- */

static ssize_t ogns_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	u16 pl1, pl2;
	u32 psf0;
	bool dgpu;
	int i, n = 0;

	if (!data->ogns_base)
		return -ENODEV;

	pl1 = clevo_ec_read16_le(data, EC_PL1T);
	pl2 = clevo_ec_read16_le(data, EC_PL2T);

	n += sysfs_emit_at(buf, n, "OGNS @ 0x%lX (ACPI NVS)\n", CLEVO_OGNS_BASE);
	n += sysfs_emit_at(buf, n, "%-8s %4s %9s %9s %9s %5s\n",
			   "profile", "ccmo", "STAPM_mW", "Fast_mW", "Long_mW", "T_C");
	for (i = 0; i < CLEVO_PROFILE_COUNT; i++) {
		n += sysfs_emit_at(buf, n, "%-8s %4u %9u %9u %9u %5u\n",
				   clevo_profiles[i].name,
				   clevo_profiles[i].ccmo,
				   clevo_ogns_read32(data, clevo_profiles[i].spt),
				   clevo_ogns_read32(data, clevo_profiles[i].fpt),
				   clevo_ogns_read32(data, clevo_profiles[i].lpt),
				   clevo_ogns_read8(data, clevo_profiles[i].thm));
	}

	psf0 = clevo_ogns_read32(data, CLEVO_OGNS_PSF0);
	dgpu = !!(psf0 & CLEVO_OGNS_PSF_DGPU_BIT);

	n += sysfs_emit_at(buf, n, "ec_mirror: PL1T=%u PL2T=%u mW (16-bit)\n", pl1, pl2);
	n += sysfs_emit_at(buf, n, "psf0=0x%08X dgpu_direct=%d (%s)\n",
			   psf0, dgpu ? 1 : 0,
			   dgpu ? "PEGP.LCD0 / RTD3 disabled" : "GP17.VGA.LCD / RTD3 capable");
	return n;
}
static DEVICE_ATTR_RO(ogns);

/* --- power_table (RO): Complete OGNS power fields (AC, battery, Fn+1, dGPU) --- */

static ssize_t power_table_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	int i, n = 0;

	if (!data->ogns_base)
		return -ENODEV;

	n += sysfs_emit_at(buf, n, "OGNS full power table @ 0x%lX\n", CLEVO_OGNS_BASE);
	n += sysfs_emit_at(buf, n, "[ac_profiles]\n");
	for (i = 0; i < CLEVO_PROFILE_COUNT; i++)
		n += sysfs_emit_at(buf, n, "  %-8s ccmo=%u stapm=%u fast=%u long=%u temp=%u\n",
				   clevo_profiles[i].name,
				   clevo_profiles[i].ccmo,
				   clevo_ogns_read32(data, clevo_profiles[i].spt),
				   clevo_ogns_read32(data, clevo_profiles[i].fpt),
				   clevo_ogns_read32(data, clevo_profiles[i].lpt),
				   clevo_ogns_read8(data, clevo_profiles[i].thm));

	n += sysfs_emit_at(buf, n, "[battery_group_d]\n  stapm=%u fast=%u long=%u\n",
			   clevo_ogns_read32(data, CLEVO_OGNS_DSPT),
			   clevo_ogns_read32(data, CLEVO_OGNS_DFPT),
			   clevo_ogns_read32(data, CLEVO_OGNS_DLPT));

	n += sysfs_emit_at(buf, n, "[fn1_group_t]\n  stapm=%u fast=%u long=%u temp=%u\n",
			   clevo_ogns_read32(data, CLEVO_OGNS_TSPT),
			   clevo_ogns_read32(data, CLEVO_OGNS_TPFT),
			   clevo_ogns_read32(data, CLEVO_OGNS_TPLT),
			   clevo_ogns_read8(data, CLEVO_OGNS_TPTM));

	n += sysfs_emit_at(buf, n, "[dgpu_tgp]\n  ac: amap=%u amip=%u acbp=%u atpf=%u\n  custom: cmap=%u ccbp=%u\n",
			   clevo_ogns_read16(data, CLEVO_OGNS_AMAP),
			   clevo_ogns_read16(data, CLEVO_OGNS_AMIP),
			   clevo_ogns_read16(data, CLEVO_OGNS_ACBP),
			   clevo_ogns_read16(data, CLEVO_OGNS_ATPF),
			   clevo_ogns_read16(data, CLEVO_OGNS_CMAP),
			   clevo_ogns_read16(data, CLEVO_OGNS_CCBP));

	n += sysfs_emit_at(buf, n, "[ec_flags]\n  prc1=0x%02X\n",
			   clevo_ec_read8(data, EC_PRC1));
	return n;
}
static DEVICE_ATTR_RO(power_table);

/* --- ogns_cap (WO): Rewrite an OGNS profile's STAPM/Fast/Long + apply DD25 --- */

static ssize_t ogns_cap_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);
	char op[16] = { 0 };
	unsigned int a, b, c;
	int idx;

	if (!clevo_params.power_write) {
		dev_warn(data->dev, "ogns_cap disabled: load with power_write=1\n");
		return -EPERM;
	}
	if (!data->ogns_base)
		return -ENODEV;

	if (sscanf(buf, "%15s %u %u %u", op, &a, &b, &c) != 4)
		return -EINVAL;
	if (a < clevo_params.power_cap_min_mw || a > clevo_params.power_cap_max_mw ||
	    b < clevo_params.power_cap_min_mw || b > clevo_params.power_cap_max_mw ||
	    c < clevo_params.power_cap_min_mw || c > clevo_params.power_cap_max_mw) {
		dev_warn(data->dev, "ogns_cap: values must be within %u..%u mW\n",
			 clevo_params.power_cap_min_mw, clevo_params.power_cap_max_mw);
		return -EINVAL;
	}

	idx = clevo_profile_index_by_name(op);
	if (idx < 0)
		return -EINVAL;

	mutex_lock(&data->state_lock);
	dev_info(data->dev, "ogns_cap[%s]: STAPM %u->%u Fast %u->%u Long %u->%u mW\n",
		 op,
		 clevo_ogns_read32(data, clevo_profiles[idx].spt), a,
		 clevo_ogns_read32(data, clevo_profiles[idx].fpt), b,
		 clevo_ogns_read32(data, clevo_profiles[idx].lpt), c);

	clevo_ogns_write32(data, clevo_profiles[idx].spt, a);
	clevo_ogns_write32(data, clevo_profiles[idx].fpt, b);
	clevo_ogns_write32(data, clevo_profiles[idx].lpt, c);
	mutex_unlock(&data->state_lock);

	clevo_acpi_eval_dd25(data->dev);
	return count;
}
static DEVICE_ATTR_WO(ogns_cap);

static struct attribute *clevo_profile_attrs[] = {
	&dev_attr_fn_max.attr,
	&dev_attr_profile.attr,
	&dev_attr_ec_power.attr,
	&dev_attr_power_reapply.attr,
	&dev_attr_ogns.attr,
	&dev_attr_power_table.attr,
	&dev_attr_ogns_cap.attr,
	NULL,
};

const struct attribute_group clevo_profile_group = {
	.attrs = clevo_profile_attrs,
};
