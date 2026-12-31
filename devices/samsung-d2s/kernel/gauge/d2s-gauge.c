// SPDX-License-Identifier: GPL-2.0
/*
 * The Note 10+'s battery level, from the fuel gauge in its MAX77705: read only.
 *
 * The kernel's own max17042 driver writes its settings into the gauge when it
 * starts. This gauge was set up by Samsung's software and has learned this
 * battery, so here nothing is ever written, to it or to the charger.
 *
 * Registers and units: Samsung's battery_v2/max77705_fuelgauge.c, with
 * fg_resistor = 5 (2 mOhm) and capacity = 0x0686 from battery_data_d2x_common.dtsi.
 *
 * No temperature: the processor is meant to measure it and write it into the
 * gauge, so what is there now is the last value from before ztOS started.
 */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>

#define GAUGE_ADDR	0x36

#define REG_REPCAP	0x05
#define REG_REPSOC	0x06
#define REG_VCELL	0x09
#define REG_CURRENT	0x0a
#define REG_AVGCURRENT	0x0b
#define REG_TTE		0x11
#define REG_DESIGNCAP	0x18
#define REG_FULLCAPREP	0x35

#define DESIGNCAP	0x0686
#define UAH(reg)	((reg) * 2500)			/* 5 uVh / 2 mOhm */
#define UA(reg)		((s16)(reg) * 3125 / 4)		/* 1.5625 uV / 2 mOhm */
#define UV(reg)		((reg) * 625 / 8)		/* 78.125 uV */
#define SECONDS(reg)	((reg) * 45 / 8)		/* 5.625 s */

/* less than this either way: the cable feeds the phone, the battery rests */
#define REST_UA		20000

static struct i2c_client *gauge;

static int gauge_status(struct i2c_client *client)
{
	int avg = i2c_smbus_read_word_data(client, REG_AVGCURRENT);
	int soc = i2c_smbus_read_word_data(client, REG_REPSOC);

	if (avg < 0)
		return avg;
	if (soc < 0)
		return soc;
	if (UA(avg) < -REST_UA)
		return POWER_SUPPLY_STATUS_DISCHARGING;
	if (soc >> 8 >= 100)
		return POWER_SUPPLY_STATUS_FULL;
	if (UA(avg) > REST_UA)
		return POWER_SUPPLY_STATUS_CHARGING;
	return POWER_SUPPLY_STATUS_NOT_CHARGING;
}

static int gauge_get(struct power_supply *psy, enum power_supply_property psp,
		     union power_supply_propval *val)
{
	struct i2c_client *client = power_supply_get_drvdata(psy);
	int reg, v;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	case POWER_SUPPLY_PROP_SCOPE:
		val->intval = POWER_SUPPLY_SCOPE_SYSTEM;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		v = gauge_status(client);
		if (v < 0)
			return v;
		val->intval = v;
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY:	   reg = REG_REPSOC; break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:	   reg = REG_VCELL; break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:	   reg = REG_CURRENT; break;
	case POWER_SUPPLY_PROP_CURRENT_AVG:	   reg = REG_AVGCURRENT; break;
	case POWER_SUPPLY_PROP_CHARGE_NOW:	   reg = REG_REPCAP; break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:	   reg = REG_FULLCAPREP; break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN: reg = REG_DESIGNCAP; break;
	case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:  reg = REG_TTE; break;
	default:
		return -EINVAL;
	}

	v = i2c_smbus_read_word_data(client, reg);
	if (v < 0)
		return v;

	switch (reg) {
	case REG_REPSOC:
		val->intval = min(v >> 8, 100);
		break;
	case REG_VCELL:
		val->intval = UV(v);
		break;
	case REG_CURRENT:
	case REG_AVGCURRENT:
		val->intval = UA(v);
		break;
	case REG_TTE:
		if (v == 0xffff)	/* not running down */
			return -ENODATA;
		val->intval = SECONDS(v);
		break;
	default:
		val->intval = UAH(v);
	}
	return 0;
}

static const enum power_supply_property gauge_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_SCOPE,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
};

static const struct power_supply_desc gauge_desc = {
	.name		= "max170xx_battery",	/* the name ztOS looks for */
	.type		= POWER_SUPPLY_TYPE_BATTERY,
	.properties	= gauge_props,
	.num_properties	= ARRAY_SIZE(gauge_props),
	.get_property	= gauge_get,
};

static int gauge_probe(struct i2c_client *client)
{
	struct power_supply_config cfg = { .drv_data = client };
	int v = i2c_smbus_read_word_data(client, REG_DESIGNCAP);

	if (v < 0)
		return v;
	if (v != DESIGNCAP) {
		dev_err(&client->dev, "design capacity %04x, not this phone's: left alone\n", v);
		return -ENODEV;
	}
	return PTR_ERR_OR_ZERO(devm_power_supply_register(&client->dev, &gauge_desc, &cfg));
}

static const struct i2c_device_id gauge_id[] = {
	{ "d2s-gauge" },
	{ }
};

static struct i2c_driver gauge_driver = {
	.driver		= { .name = "d2s-gauge" },
	.probe		= gauge_probe,
	.id_table	= gauge_id,
};

/* the device tree has no gauge, so that max17042 does not take it */
static int __init gauge_init(void)
{
	struct i2c_board_info info = { I2C_BOARD_INFO("d2s-gauge", GAUGE_ADDR) };
	struct i2c_adapter *bus;
	struct device_node *np;
	int err;

	if (!of_machine_is_compatible("samsung,d2s"))
		return -ENODEV;
	np = of_find_node_by_path("i2c1");
	bus = of_get_i2c_adapter_by_node(np);
	of_node_put(np);
	if (!bus)
		return -ENODEV;

	err = i2c_add_driver(&gauge_driver);
	if (!err) {
		gauge = i2c_new_client_device(bus, &info);
		if (IS_ERR(gauge)) {
			err = PTR_ERR(gauge);
			i2c_del_driver(&gauge_driver);
		}
	}
	i2c_put_adapter(bus);
	return err;
}

static void __exit gauge_exit(void)
{
	i2c_unregister_device(gauge);
	i2c_del_driver(&gauge_driver);
}

module_init(gauge_init);
module_exit(gauge_exit);
MODULE_DESCRIPTION("Galaxy Note 10+ battery level, read only");
MODULE_LICENSE("GPL");
