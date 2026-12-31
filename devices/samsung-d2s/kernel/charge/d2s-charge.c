// SPDX-License-Identifier: GPL-2.0
/*
 * The Note 10+ keeps charging: the charger's "still here" signal, nothing else.
 *
 * The bootloader sets the MAX77705's charger up (4.35 V; 900 mA from a computer,
 * 2100 mA from a wall charger) with its watchdog on: 80 s without a sign of life and it stops charging. Samsung's
 * driver gives that sign by writing 01 to WDTCLR, bits 1:0 of CHG_CNFG_06
 * (max77705_chg_set_wdtmr_kick() in battery_v2/max77705_charger.c). So does this
 * one. It is the only write here: voltage, current and mode are never set.
 *
 * It is given only while everything below is as it should be. When it is not, or
 * this module is gone, or the kernel hangs, the charger stops by itself.
 *
 * dry_run=1 (the default): all the checks, and no write at all.
 */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#define CHARGER_ADDR	0x69

#define CHG_CNFG_00	0xb7
#define CHG_CNFG_02	0xb9
#define CHG_CNFG_04	0xbb
#define CHG_CNFG_06	0xbd
#define CHG_CNFG_09	0xc0
#define WDTCLR_MASK	0x03
#define WDTCLR		0x01

/* what the bootloader sets; anything else: hands off */
#define WANT_00		0x15	/* charger and buck on, watchdog on */
#define WANT_04		0x13	/* 4.35 V */
#define WANT_06		0x0c	/* settings unlocked, WDTCLR aside */
/* started on a computer: 900 mA to the battery, 900 mA from the cable */
#define USB_02		0x52
#define USB_09		0x23
/* on a wall charger: 2100 and 1800, default_*_current in Samsung's device tree */
#define WALL_02		0x6a
#define WALL_09		0x47

/*
 * In 1/1000 C, and where it goes on again. Samsung charges this battery from 0 to
 * 50 C, but only from 18 to 41 with these settings: above, it lowers the voltage
 * to 4.15 V, below, the current. Nothing is set here, so outside it stops.
 * (swelling_high_temp_block, swelling_low_temp_block_3rd in Samsung's device tree)
 */
#define HOT		41000
#define HOT_OVER	39000
#define COLD		18000
#define COLD_OVER	19000
#define UV_MAX		4370000
#define FULL		100
#define FULL_OVER	97

#define EVERY		(20 * HZ)

static bool dry_run = true;
module_param(dry_run, bool, 0444);
MODULE_PARM_DESC(dry_run, "only check and report, never write (default)");

static struct i2c_client *charger;
static struct delayed_work work;
static const char *last;

/* NULL: go on charging; or why not. @was: it was charging so far */
static const char *why_not(int c00, int c02, int c04, int c06, int c09, int temp, int uv, int soc, bool was)
{
	if (c00 != WANT_00 || c04 != WANT_04 || (c06 & ~WDTCLR_MASK) != WANT_06 ||
	    !((c02 == USB_02 && c09 == USB_09) || (c02 == WALL_02 && c09 == WALL_09)))
		return "the charger is not set as the bootloader sets it";
	if (temp >= (was ? HOT : HOT_OVER))
		return "the battery is too hot";
	if (temp <= (was ? COLD : COLD_OVER))
		return "the battery is too cold";
	if (uv <= 0 || uv > UV_MAX)
		return "the battery's voltage is not right";
	if (soc < 0 || soc >= (was ? FULL : FULL_OVER))
		return "the battery is full";
	return NULL;
}

static int battery(struct power_supply *psy, enum power_supply_property psp, int *val)
{
	union power_supply_propval v;
	int err = power_supply_get_property(psy, psp, &v);

	if (!err)
		*val = v.intval;
	return err;
}

static const char *check(int *c06)
{
	struct thermal_zone_device *tz = thermal_zone_get_zone_by_name("battery-thermal");
	struct power_supply *psy;
	int c00, c02, c04, c09, temp, uv, soc, err;

	if (IS_ERR(tz) || thermal_zone_get_temp(tz, &temp))
		return "no battery temperature";

	psy = power_supply_get_by_name("max170xx_battery");
	if (!psy)
		return "no battery level";
	err = battery(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &uv);
	if (!err)
		err = battery(psy, POWER_SUPPLY_PROP_CAPACITY, &soc);
	power_supply_put(psy);
	if (err)
		return "no battery level";

	c00 = i2c_smbus_read_byte_data(charger, CHG_CNFG_00);
	c02 = i2c_smbus_read_byte_data(charger, CHG_CNFG_02);
	c04 = i2c_smbus_read_byte_data(charger, CHG_CNFG_04);
	*c06 = i2c_smbus_read_byte_data(charger, CHG_CNFG_06);
	c09 = i2c_smbus_read_byte_data(charger, CHG_CNFG_09);
	if (c00 < 0 || c02 < 0 || c04 < 0 || *c06 < 0 || c09 < 0)
		return "the charger does not answer";

	return why_not(c00, c02, c04, *c06, c09, temp, uv, soc, !last);
}

static void charge_work(struct work_struct *w)
{
	const char *why;
	int c06, val;

	why = check(&c06);
	if (!why) {
		val = (c06 & ~WDTCLR_MASK) | WDTCLR;
		if (dry_run)
			dev_info(&charger->dev, "dry run: would write %#04x to %#04x\n", val, CHG_CNFG_06);
		else if (i2c_smbus_write_byte_data(charger, CHG_CNFG_06, val))	/* the only write */
			why = "the charger does not answer";
	}
	if (why != last)
		dev_info(&charger->dev, "%s\n", why ?: "charging goes on");
	last = why;
	queue_delayed_work(system_freezable_wq, &work, EVERY);
}

static int __init charge_init(void)
{
	struct i2c_adapter *bus;
	struct device_node *np;

	if (!of_machine_is_compatible("samsung,d2s"))
		return -ENODEV;
	np = of_find_node_by_path("i2c1");
	bus = of_get_i2c_adapter_by_node(np);
	of_node_put(np);
	if (!bus)
		return -ENODEV;
	/* takes the address, so that no other driver can */
	charger = i2c_new_dummy_device(bus, CHARGER_ADDR);
	i2c_put_adapter(bus);
	if (IS_ERR(charger))
		return PTR_ERR(charger);

	last = "not checked yet";
	INIT_DELAYED_WORK(&work, charge_work);
	queue_delayed_work(system_freezable_wq, &work, 0);
	return 0;
}

static void __exit charge_exit(void)
{
	cancel_delayed_work_sync(&work);
	i2c_unregister_device(charger);
}

module_init(charge_init);
module_exit(charge_exit);
MODULE_DESCRIPTION("Galaxy Note 10+: keeps the charger's watchdog content");
MODULE_LICENSE("GPL");
