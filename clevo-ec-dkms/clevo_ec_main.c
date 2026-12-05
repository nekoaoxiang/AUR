// SPDX-License-Identifier: GPL-2.0
/*
 * clevo_ec_main.c - Platform driver, module parameters, PM suspend/resume,
 *                   and lifecycle orchestration for Clevo/Colorful EC.
 *
 * Verified hardware: COLORFIRE MEOW R16 24H (Ryzen 9 7845HX + RTX 4070 Laptop).
 */

#include <linux/acpi.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm.h>

#include "clevo_ec.h"

/* ------------------------------------------------------------------ */
/* Module parameters                                                   */
/* ------------------------------------------------------------------ */

struct clevo_ec_params clevo_params = {
	.rpm_offsets		= { EC_F1CR, EC_F2CR, EC_F3CR, EC_F4CR },
	.temp_offsets		= { EC_TMP, EC_TMPA, EC_TMPB, EC_TMPD },
	.pwm_rpm_max		= { 4867, 4427, 4867, 4427 },
	.pwm_offset		= EC_XFAN,
	.nr_fans		= 2,
	.nr_temps		= 1,
	.nr_pwm			= 2,
	.pwm_mode		= 0,
	.pwm_source		= 0,
	.pwm_rpm_min		= 1860,
	.pwm_min_duty		= 60,
	.pwm_ec_max		= 200,
	.min_rpm		= 1500,
	.crit_temp		= 105,
	.rpm_endian		= 1,
	.rpm_scale		= 1,
	.rgb_zone		= 0,
	.power_cap_min_mw	= 5000,
	.power_cap_max_mw	= 120000,
	.pwm_write		= false,
	.power_write		= false,
	.battery_write		= true,
	.curve_write		= false,
	.rgb_enable		= true,
	.allow_poke		= false,
	.debug_attrs		= false,
	.fan_labels_raw		= "CPU,GPU",
	.temp_labels_raw	= "CPU,EC-0x0A,EC-0x0B,EC-0x0D",
};

static int n_rpm_offs;
module_param_array_named(rpm_offsets, clevo_params.rpm_offsets, ushort, &n_rpm_offs, 0444);
MODULE_PARM_DESC(rpm_offsets, "Fan RPM register offsets (default 0x2B6,0x2B8,0x2BA,0x270)");

static int n_temp_offs;
module_param_array_named(temp_offsets, clevo_params.temp_offsets, ushort, &n_temp_offs, 0444);
MODULE_PARM_DESC(temp_offsets, "Temperature register offsets (default 0x007,0x00A,0x00B,0x00D)");

static int n_pwm_max;
module_param_array_named(pwm_rpm_max, clevo_params.pwm_rpm_max, ushort, &n_pwm_max, 0444);
MODULE_PARM_DESC(pwm_rpm_max, "Upper RPM calibration for pwm_source=1 (default 4867,4427)");

module_param_named(pwm_offset, clevo_params.pwm_offset, ushort, 0444);
MODULE_PARM_DESC(pwm_offset, "Legacy global PWM register offset (default 0x0E7 XFAN)");

module_param_named(nr_fans, clevo_params.nr_fans, uint, 0444);
MODULE_PARM_DESC(nr_fans, "Number of fan channels to expose (1..4, default 2)");

module_param_named(nr_temps, clevo_params.nr_temps, uint, 0444);
MODULE_PARM_DESC(nr_temps, "Number of temperature channels to expose (1..4, default 1)");

module_param_named(nr_pwm, clevo_params.nr_pwm, uint, 0444);
MODULE_PARM_DESC(nr_pwm, "Number of PWM channels to expose (1..4, default 2)");

module_param_named(pwm_mode, clevo_params.pwm_mode, uint, 0444);
MODULE_PARM_DESC(pwm_mode, "PWM backend: 0=per-fan FCMD 0xC1 (default), 1=legacy XFAN(0xE7)");

module_param_named(pwm_source, clevo_params.pwm_source, uint, 0444);
MODULE_PARM_DESC(pwm_source, "PWM read source: 0=duty control (default), 1=RPM load monitor (ro)");

module_param_named(pwm_rpm_min, clevo_params.pwm_rpm_min, uint, 0444);
MODULE_PARM_DESC(pwm_rpm_min, "Lower RPM floor for pwm_source=1 (default 1860)");

module_param_named(pwm_min_duty, clevo_params.pwm_min_duty, uint, 0644);
MODULE_PARM_DESC(pwm_min_duty, "Minimum duty clamp in FCMD 0xC1 mode (0..255, default 60)");

module_param_named(pwm_ec_max, clevo_params.pwm_ec_max, uint, 0444);
MODULE_PARM_DESC(pwm_ec_max, "EC native full-scale duty value (default 200)");

module_param_named(min_rpm, clevo_params.min_rpm, uint, 0644);
MODULE_PARM_DESC(min_rpm, "Manual-mode anti-stall watchdog floor for fan1 RPM (default 1500)");

module_param_named(crit_temp, clevo_params.crit_temp, uint, 0644);
MODULE_PARM_DESC(crit_temp, "Reported temp1_crit in Celsius (informational only, default 105)");

module_param_named(rpm_endian, clevo_params.rpm_endian, uint, 0644);
MODULE_PARM_DESC(rpm_endian, "Fan RPM byte order: 0=little-endian, 1=big-endian (default)");

module_param_named(rpm_scale, clevo_params.rpm_scale, uint, 0644);
MODULE_PARM_DESC(rpm_scale, "Fan RPM scale multiplier (default 1)");

module_param_named(rgb_zone, clevo_params.rgb_zone, uint, 0444);
MODULE_PARM_DESC(rgb_zone, "Keyboard RGB zone index (0..2, default 0)");

module_param_named(power_cap_min_mw, clevo_params.power_cap_min_mw, uint, 0444);
MODULE_PARM_DESC(power_cap_min_mw, "Minimum writable power cap in mW (default 5000)");

module_param_named(power_cap_max_mw, clevo_params.power_cap_max_mw, uint, 0444);
MODULE_PARM_DESC(power_cap_max_mw, "Maximum writable power cap in mW (default 120000)");

module_param_named(pwm_write, clevo_params.pwm_write, bool, 0444);
MODULE_PARM_DESC(pwm_write, "Allow writing pwm* and pwm*_enable (default false)");

module_param_named(power_write, clevo_params.power_write, bool, 0444);
MODULE_PARM_DESC(power_write, "Allow writing power*_cap and ogns_cap (default false)");

module_param_named(battery_write, clevo_params.battery_write, bool, 0444);
MODULE_PARM_DESC(battery_write, "Allow writing charge_control_*_threshold (default true)");

module_param_named(curve_write, clevo_params.curve_write, bool, 0444);
MODULE_PARM_DESC(curve_write, "Allow writing inert fan_curve table (experimental, default false)");

module_param_named(rgb_enable, clevo_params.rgb_enable, bool, 0444);
MODULE_PARM_DESC(rgb_enable, "Register rgb:kbd_backlight LED device (default true)");

module_param_named(allow_poke, clevo_params.allow_poke, bool, 0444);
MODULE_PARM_DESC(allow_poke, "Enable whitelisted poke/raw_cmd/rgb/mailbox_test debug writes (default false)");

module_param_named(debug_attrs, clevo_params.debug_attrs, bool, 0444);
MODULE_PARM_DESC(debug_attrs, "Expose diagnostic sysfs attributes (raw, fans, dump, cmdscan, fan_curve; default false)");

module_param_string(labels, clevo_params.fan_labels_raw,
		    sizeof(clevo_params.fan_labels_raw), 0444);
MODULE_PARM_DESC(labels, "Comma-separated fan labels (default CPU,GPU)");

module_param_string(temp_labels, clevo_params.temp_labels_raw,
		    sizeof(clevo_params.temp_labels_raw), 0444);
MODULE_PARM_DESC(temp_labels, "Comma-separated temperature labels (default CPU,EC-0x0A,EC-0x0B,EC-0x0D)");

/* ------------------------------------------------------------------ */
/* Parameter validation & resource cleanup helpers                     */
/* ------------------------------------------------------------------ */

static int clevo_validate_params(void)
{
	int i;

	if (clevo_params.nr_fans < 1 || clevo_params.nr_fans > CLEVO_EC_MAX_CH) {
		pr_err(DRIVER_NAME ": nr_fans must be 1..%d\n", CLEVO_EC_MAX_CH);
		return -EINVAL;
	}
	if (clevo_params.nr_temps < 1 || clevo_params.nr_temps > CLEVO_EC_MAX_CH) {
		pr_err(DRIVER_NAME ": nr_temps must be 1..%d\n", CLEVO_EC_MAX_CH);
		return -EINVAL;
	}
	if (clevo_params.nr_pwm < 1 || clevo_params.nr_pwm > CLEVO_EC_MAX_CH) {
		pr_err(DRIVER_NAME ": nr_pwm must be 1..%d\n", CLEVO_EC_MAX_CH);
		return -EINVAL;
	}
	if (clevo_params.pwm_mode > 1 || clevo_params.pwm_source > 1) {
		pr_err(DRIVER_NAME ": pwm_mode and pwm_source must be 0 or 1\n");
		return -EINVAL;
	}
	if (clevo_params.rgb_zone > 2) {
		pr_err(DRIVER_NAME ": rgb_zone must be 0..2\n");
		return -EINVAL;
	}
	if (clevo_params.pwm_min_duty > 255 || clevo_params.pwm_ec_max > 255) {
		pr_err(DRIVER_NAME ": pwm_min_duty and pwm_ec_max must be <= 255\n");
		return -EINVAL;
	}
	if (clevo_params.pwm_offset >= CLEVO_EC_RAM_SIZE) {
		pr_err(DRIVER_NAME ": pwm_offset 0x%X out of EC RAM bounds\n",
		       clevo_params.pwm_offset);
		return -EINVAL;
	}
	if (clevo_params.power_cap_min_mw > clevo_params.power_cap_max_mw) {
		pr_err(DRIVER_NAME ": power_cap_min_mw > power_cap_max_mw\n");
		return -EINVAL;
	}
	if (clevo_params.rpm_scale == 0) {
		pr_err(DRIVER_NAME ": rpm_scale must be >= 1\n");
		return -EINVAL;
	}

	for (i = 0; i < CLEVO_EC_MAX_CH; i++) {
		if ((u32)clevo_params.rpm_offsets[i] + 1 >= CLEVO_EC_RAM_SIZE) {
			pr_err(DRIVER_NAME ": rpm_offsets[%d]=0x%X out of bounds\n",
			       i, clevo_params.rpm_offsets[i]);
			return -EINVAL;
		}
		if (clevo_params.temp_offsets[i] >= CLEVO_EC_RAM_SIZE) {
			pr_err(DRIVER_NAME ": temp_offsets[%d]=0x%X out of bounds\n",
			       i, clevo_params.temp_offsets[i]);
			return -EINVAL;
		}
	}
	return 0;
}

static void clevo_unmap_ec(void *base)
{
	iounmap((void __iomem *)base);
}

static void clevo_unmap_ogns(void *base)
{
	acpi_os_unmap_memory((void __iomem *)base, CLEVO_OGNS_SIZE);
}

/* ------------------------------------------------------------------ */
/* Platform driver probe / remove / shutdown / PM                      */
/* ------------------------------------------------------------------ */

static int clevo_ec_probe(struct platform_device *pdev)
{
	struct clevo_ec_data *data;
	u8 seen[256] = { 0 };
	int i, distinct = 0, ccmo, ret;
	acpi_handle h;

	if (!clevo_ec_window_reserved()) {
		dev_err(&pdev->dev,
			"EC RAM 0x%08lX intersects System RAM; refusing to load\n",
			CLEVO_EC_RAM_BASE);
		return -ENODEV;
	}

	data = devm_kzalloc(&pdev->dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->dev = &pdev->dev;
	data->raw_cmd_ret = -1;
	mutex_init(&data->ec_lock);
	mutex_init(&data->state_lock);
	platform_set_drvdata(pdev, data);

	/* 1) Map EC RAM MMIO window */
	data->ec_base = ioremap(CLEVO_EC_RAM_BASE, CLEVO_EC_RAM_SIZE);
	if (!data->ec_base) {
		dev_err(&pdev->dev, "ioremap(0x%08lX) failed\n", CLEVO_EC_RAM_BASE);
		return -ENOMEM;
	}
	ret = devm_add_action_or_reset(&pdev->dev, clevo_unmap_ec,
				       (void __force *)data->ec_base);
	if (ret)
		return ret;

	/* Liveness check: dead window usually reads all-0x00 or all-0xFF */
	for (i = 0; i < 0x300; i++) {
		u8 b = clevo_ec_read8(data, i);

		if (!seen[b]) {
			seen[b] = 1;
			distinct++;
		}
	}
	if (distinct <= 2) {
		dev_err(&pdev->dev,
			"EC RAM window appears dead (distinct=%d); refusing to load\n",
			distinct);
		return -ENODEV;
	}

	/* 2) Map OGNS ACPI NVS once for the driver lifetime (non-fatal if absent) */
	data->ogns_base = acpi_os_map_memory(CLEVO_OGNS_BASE, CLEVO_OGNS_SIZE);
	if (data->ogns_base) {
		ret = devm_add_action_or_reset(&pdev->dev, clevo_unmap_ogns,
					       (void __force *)data->ogns_base);
		if (ret)
			return ret;
	} else {
		dev_warn(&pdev->dev, "failed to map OGNS NVS @ 0x%lX\n",
			 CLEVO_OGNS_BASE);
	}

	dev_info(&pdev->dev, "EC VER=0x%02X/0x%02X distinct=%d FLSH=%u\n",
		 clevo_ec_read8(data, EC_VER1),
		 clevo_ec_read8(data, EC_VER2),
		 distinct, clevo_ec_is_flashing(data) ? 1 : 0);

	/* Log ACPI profile entry & initial gear */
	ccmo = clevo_acpi_read_ccmo();
	if (ACPI_SUCCESS(acpi_get_handle(NULL, CLEVO_ACPI_ZEVT_PATH, &h)))
		dev_info(&pdev->dev,
			 "ACPI %s present; initial CCMO=%d PL1T=%u mW%s\n",
			 CLEVO_ACPI_ZEVT_PATH, ccmo,
			 clevo_ec_read16_le(data, EC_PL1T),
			 (ccmo == 0) ? " (quiet gear; use clevo-ec-profile for office/perf)" : "");
	else
		dev_warn(&pdev->dev, "ACPI %s not found; profile switching unavailable\n",
			 CLEVO_ACPI_ZEVT_PATH);

	/* 3) Register hwmon + watchdog cleanup action */
	ret = clevo_ec_hwmon_init(data);
	if (ret) {
		dev_err(&pdev->dev, "hwmon registration failed: %d\n", ret);
		return ret;
	}

	/* 4) Keyboard RGB LED (non-fatal) */
	clevo_ec_led_init(data);

	/* 5) Battery charge control hook (non-fatal; hwmon attrs always exist) */
	clevo_ec_battery_init(data);

	dev_info(&pdev->dev,
		 "ready v%s (fans=%u temps=%u pwm=%u mode=%s pwm_write=%d debug=%d)\n",
		 DRIVER_VERSION, clevo_params.nr_fans, clevo_params.nr_temps,
		 clevo_params.nr_pwm,
		 clevo_params.pwm_source ? "load-ro" :
		 (clevo_params.pwm_mode == 0 ? "fcmd-0xc1" : "xfan"),
		 clevo_params.pwm_write, clevo_params.debug_attrs);
	return 0;
}

static void clevo_ec_shutdown(struct platform_device *pdev)
{
	struct clevo_ec_data *data = platform_get_drvdata(pdev);

	if (data)
		clevo_ec_hwmon_suspend(data);
}

static int clevo_ec_suspend(struct device *dev)
{
	struct clevo_ec_data *data = dev_get_drvdata(dev);

	if (data)
		clevo_ec_hwmon_suspend(data);
	return 0;
}

static int clevo_ec_resume(struct device *dev)
{
	/*
	 * Fans stay safely in EC auto after resume until userspace (clevo-ec-curve)
	 * re-engages manual control. Keyboard RGB is restored by LED_CORE_SUSPENDRESUME.
	 */
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(clevo_ec_pm_ops, clevo_ec_suspend, clevo_ec_resume);

static struct platform_driver clevo_ec_driver = {
	.probe		= clevo_ec_probe,
	.shutdown	= clevo_ec_shutdown,
	.driver		= {
		.name	= DRIVER_NAME,
		.pm	= pm_sleep_ptr(&clevo_ec_pm_ops),
	},
};

static struct platform_device *clevo_ec_pdev;

static int __init clevo_ec_init(void)
{
	int ret;

	ret = clevo_validate_params();
	if (ret)
		return ret;

	ret = platform_driver_register(&clevo_ec_driver);
	if (ret)
		return ret;

	clevo_ec_pdev = platform_device_register_simple(DRIVER_NAME, -1, NULL, 0);
	if (IS_ERR(clevo_ec_pdev)) {
		ret = PTR_ERR(clevo_ec_pdev);
		clevo_ec_pdev = NULL;
		platform_driver_unregister(&clevo_ec_driver);
		return ret;
	}
	return 0;
}

static void __exit clevo_ec_exit(void)
{
	platform_device_unregister(clevo_ec_pdev);
	platform_driver_unregister(&clevo_ec_driver);
}

module_init(clevo_ec_init);
module_exit(clevo_ec_exit);

MODULE_AUTHOR("aoxiang1221");
MODULE_DESCRIPTION("Clevo/Colorful EC driver: hwmon fans/temps, keyboard RGB, performance profiles, battery charge thresholds");
MODULE_LICENSE("GPL");
MODULE_VERSION(DRIVER_VERSION);
