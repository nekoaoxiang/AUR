// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_probe.c - Standalone read-only diagnostic probe for Clevo/Colorful EC
 *
 * Performs NO configuration writes (only optional read-only FCMD queries with
 * flags=0x80). Run this first on an untested machine to verify the EC RAM
 * window, byte order, firmware version, and mailbox closure.
 */

#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "clevo_ec_regs.h"

#define PROBE_NAME "clevo_ec_probe"

static bool dump;
module_param(dump, bool, 0444);
MODULE_PARM_DESC(dump, "Dump EC RAM 0x000-0x2FF to dmesg (default: false)");

static bool probe_cmds = true;
module_param(probe_cmds, bool, 0444);
MODULE_PARM_DESC(probe_cmds, "Scan read-only FCMD indices (default: true)");

static uint sample_gap_ms = 2000;
module_param(sample_gap_ms, uint, 0444);
MODULE_PARM_DESC(sample_gap_ms, "Delay between two snapshots in ms, 0=skip 2nd (default: 2000)");

static void __iomem *probe_base;
static DEFINE_MUTEX(probe_lock);

static u8 pr_read8(u16 off)
{
	return readb(probe_base + off);
}

static u16 pr_read16_le(u16 off)
{
	return (u16)pr_read8(off) | ((u16)pr_read8(off + 1) << 8);
}

static u16 pr_read16_be(u16 off)
{
	return ((u16)pr_read8(off) << 8) | pr_read8(off + 1);
}

static bool pr_is_flashing(void)
{
	return !!(pr_read8(EC_FLSH) & EC_FLSH_BIT);
}

static int pr_ec_ro_cmd(u8 len, u8 cmd, u8 fdat, u8 fbuf, u8 resp[6])
{
	int i, k, ret = 0;
	u8 v = 0;

	mutex_lock(&probe_lock);
	for (i = 0; i < CLEVO_EC_CMD_TIMEOUT_MS; i++) {
		if (ec_read(EC_FCMD, &v)) {
			ret = -ENODEV;
			goto out;
		}
		if (!v)
			break;
		usleep_range(900, 1100);
	}
	if (pr_is_flashing()) {
		ret = -EBUSY;
		goto out;
	}

	if (len >= 2 && ec_write(EC_FDAT, fdat)) {
		ret = -EIO;
		goto out;
	}
	if (len >= 3 && ec_write(EC_FBUF, fbuf)) {
		ret = -EIO;
		goto out;
	}
	if (ec_write(EC_FCMD, cmd)) {
		ret = -EIO;
		goto out;
	}

	for (i = 0; i < CLEVO_EC_CMD_TIMEOUT_MS; i++) {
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

	for (k = 0; k < 6; k++) {
		if (ec_read(EC_FCMD + k, &resp[k])) {
			ret = -ENODEV;
			goto out;
		}
	}
out:
	mutex_unlock(&probe_lock);
	return ret;
}

static void probe_snapshot(const char *tag)
{
	pr_info(PROBE_NAME ": ---- snapshot [%s] ----\n", tag);
	pr_info(PROBE_NAME ": temp  TMP=%3u FANT=%3u SKNT=%3u AMBT=%3u AC0=%3u PSV=%3u CRT=%3u\n",
		pr_read8(EC_TMP), pr_read8(EC_FANT), pr_read8(EC_SKNT),
		pr_read8(EC_AMBT), pr_read8(EC_AC0), pr_read8(EC_PSV),
		pr_read8(EC_CRT));
	pr_info(PROBE_NAME ": F?CR(BE) F1CR=%5u F2CR=%5u F3CR=%5u F4CR=%5u\n",
		pr_read16_be(EC_F1CR), pr_read16_be(EC_F2CR),
		pr_read16_be(EC_F3CR), pr_read16_be(EC_F4CR));
	pr_info(PROBE_NAME ": SF?R(BE) SF1R=%5u SF2R=%5u SF3R=%5u SF4R=%5u\n",
		pr_read16_be(EC_SF1R), pr_read16_be(EC_SF2R),
		pr_read16_be(EC_SF3R), pr_read16_be(EC_SF4R));
	pr_info(PROBE_NAME ": RPM(LE)  RPM1=%5u RPM2=%5u RPM3=%5u RPM4=%5u\n",
		pr_read16_le(EC_RPM1), pr_read16_le(EC_RPM2),
		pr_read16_le(EC_RPM3), pr_read16_le(EC_RPM4));
	pr_info(PROBE_NAME ": power    PL1T=%5u PL2T=%5u mW  ADP=%u PDFG=%u PRC1=0x%02X\n",
		pr_read16_le(EC_PL1T), pr_read16_le(EC_PL2T),
		!!(pr_read8(EC_ADP) & EC_ADP_BIT),
		!!(pr_read8(EC_PDFG) & EC_PDFG_BIT),
		pr_read8(EC_PRC1));
	pr_info(PROBE_NAME ": ctrl     XFAN=%3u FLSH=%u ECKS=0x%02X OEM3=0x%04X OEM4=0x%02X\n",
		pr_read8(EC_XFAN), pr_is_flashing() ? 1 : 0,
		pr_read8(EC_ECKS), pr_read16_le(EC_OEM3), pr_read8(EC_OEM4));
	pr_info(PROBE_NAME ": rgb      KLC=%3u/%3u/%3u KMC=%3u/%3u/%3u KRC=%3u/%3u/%3u KBLD=%3u\n",
		pr_read8(EC_KLCR), pr_read8(EC_KLCR_G), pr_read8(EC_KLCR_B),
		pr_read8(EC_KMCR), pr_read8(EC_KMCR_G), pr_read8(EC_KMCR_B),
		pr_read8(EC_KRCR), pr_read8(EC_KRCR_G), pr_read8(EC_KRCR_B),
		pr_read8(EC_KBLD));
}

struct probe_cmd_desc {
	u8 cmd, fdat, fbuf, len;
	const char *note;
};

static const struct probe_cmd_desc probe_cmd_table[] = {
	{ EC_CMD_READ_INFO,  0x00, 0, 2, "C0/00 DEVT DE0C/DE0B/DE0A" },
	{ EC_CMD_READ_INFO,  0x01, 0, 2, "C0/01 DEVT DE0D/DE0E/DE0F" },
	{ EC_CMD_READ_INFO,  0x02, 0, 2, "C0/02 DEVT DE08" },
	{ EC_CMD_READ_INFO,  0x03, 0, 2, "C0/03 DEVT DE07/DE09" },
	{ EC_CMD_READ_INFO,  0x0C, 0, 2, "C0/0C DEVT W022..W025" },
	{ EC_CMD_READ_INDEX, 0xA2, 0, 2, "B8/A2 ZEVT 0x61 caps/Fn+1" },
	{ 0xD7,              0x00, 0, 2, "D7/00 DEVT W017" },
	{ 0xDD,              0x06, 0, 2, "DD/06 display link" },
	{ 0xDD,              0x01, 0x01, 3, "DD/01 panel brightness" },
};

static int __init clevo_ec_probe_init(void)
{
	u8 seen[256] = { 0 };
	u8 v_port = 0, v_mem = 0;
	int ret_port, i, distinct = 0, all_ff = 0, all_zero = 0;
	bool reserved;

	pr_info(PROBE_NAME ": ==== Clevo EC RAM probe (read-only) ====\n");

	reserved = region_intersects(CLEVO_EC_RAM_BASE, CLEVO_EC_RAM_SIZE,
				     IORESOURCE_SYSTEM_RAM, IORES_DESC_NONE)
		   != REGION_INTERSECTS;
	if (!reserved) {
		pr_err(PROBE_NAME ": window 0x%08lX intersects System RAM; aborting safely\n",
		       CLEVO_EC_RAM_BASE);
		return -ENODEV;
	}
	pr_info(PROBE_NAME ": window 0x%08lX..0x%08lX reserved (safe to ioremap)\n",
		CLEVO_EC_RAM_BASE, CLEVO_EC_RAM_BASE + CLEVO_EC_RAM_SIZE - 1);

	probe_base = ioremap(CLEVO_EC_RAM_BASE, CLEVO_EC_RAM_SIZE);
	if (!probe_base) {
		pr_err(PROBE_NAME ": ioremap failed\n");
		return -ENOMEM;
	}

	for (i = 0; i < 0x300; i++) {
		u8 b = pr_read8(i);

		if (!seen[b]) {
			seen[b] = 1;
			distinct++;
		}
		all_ff += (b == 0xFF);
		all_zero += (b == 0x00);
	}
	pr_info(PROBE_NAME ": liveness: distinct=%d/256 all-FF=%d/768 all-zero=%d/768\n",
		distinct, all_ff, all_zero);

	pr_info(PROBE_NAME ": EC VER1=0x%02X VER2=0x%02X CLCD=0x%02X\n",
		pr_read8(EC_VER1), pr_read8(EC_VER2), pr_read8(EC_CLCD));

	ret_port = ec_read(EC_FCMD, &v_port);
	v_mem = pr_read8(EC_FCMD);
	pr_info(PROBE_NAME ": FCMD(0x%03X) port=%s(0x%02X) mem=0x%02X\n",
		EC_FCMD, ret_port ? "err" : "ok", v_port, v_mem);

	probe_snapshot("t0");
	if (sample_gap_ms) {
		msleep(sample_gap_ms);
		probe_snapshot("t1");
	}

	if (dump) {
		u8 *buf = kmalloc(0x300, GFP_KERNEL);

		if (buf) {
			for (i = 0; i < 0x300; i++)
				buf[i] = pr_read8(i);
			print_hex_dump(KERN_INFO, "ECRAM: ", DUMP_PREFIX_OFFSET,
				       16, 1, buf, 0x300, false);
			kfree(buf);
		}
	}

	if (probe_cmds) {
		size_t idx;

		for (idx = 0; idx < ARRAY_SIZE(probe_cmd_table); idx++) {
			const struct probe_cmd_desc *c = &probe_cmd_table[idx];
			u8 resp[6] = { 0 };
			int ret = pr_ec_ro_cmd(c->len, c->cmd, c->fdat, c->fbuf, resp);

			if (ret)
				pr_warn(PROBE_NAME ": cmd=0x%02X idx=0x%02X -> %d\n",
					c->cmd, c->fdat, ret);
			else
				pr_info(PROBE_NAME ": cmd=0x%02X idx=0x%02X -> %02X %02X %02X %02X %02X %02X [%s]\n",
					c->cmd, c->fdat,
					resp[0], resp[1], resp[2],
					resp[3], resp[4], resp[5], c->note);
		}
	}

	pr_info(PROBE_NAME ": ==== probe done ====\n");
	return 0;
}

static void __exit clevo_ec_probe_exit(void)
{
	if (probe_base)
		iounmap(probe_base);
}

module_init(clevo_ec_probe_init);
module_exit(clevo_ec_probe_exit);

MODULE_AUTHOR("aoxiang1221");
MODULE_DESCRIPTION("Read-only diagnostic probe for Clevo/Colorful EC RAM");
MODULE_LICENSE("GPL");
MODULE_VERSION("3.0.1");
