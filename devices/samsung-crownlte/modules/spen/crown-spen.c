// SPDX-License-Identifier: GPL-2.0-only
/* Crown W9018 normal-mode digitizer. No boot address or firmware commands.
 * Board wiring/ranges: original SM-N960F DT, wacom@56.
 * Packet layout: Lineage universal9810 5a2dd7d6f3a05168d2f1303c3b29e9e9fa39b781,
 * drivers/input/wacom/wacom_i2c.c and wacom.h.
 */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_data/i2c-gpio.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include "packet.h"

#define BUS 99
#define MAX_X CROWN_PEN_MAX_X
#define MAX_Y CROWN_PEN_MAX_Y
#define MAX_PRESSURE CROWN_PEN_PRESSURE
static struct platform_device *bus_device, *self;
static struct i2c_client *pen;
static struct input_dev *input;
static struct gpio_desc *power_gpio, *firm_gpio, *irq_gpio, *detect_gpio;
static void __iomem *pinctrl;
static int old_power_dir = -1, old_power, old_firm_dir = -1, old_firm;
static int irq = -1;
static bool tables, registered, active;
static bool present;
static unsigned long samples, errors, idle_releases, last_sample, max_pressure_seen;
static unsigned long drain_limits, recovered_irqs;
static DEFINE_MUTEX(report_lock);
static void pen_watchdog(struct work_struct *work);
static void drain_packets_locked(void);
static DECLARE_DELAYED_WORK(release_work, pen_watchdog);
module_param(samples, ulong, 0444);
module_param(errors, ulong, 0444);
module_param(idle_releases, ulong, 0444);
module_param(present, bool, 0444);
module_param(max_pressure_seen, ulong, 0444);
module_param(active, bool, 0444);
module_param(drain_limits, ulong, 0444);
module_param(recovered_irqs, ulong, 0444);
static struct gpiod_lookup_table bus_pins = {
	.dev_id = "i2c-gpio.99", .table = {
		GPIO_LOOKUP_IDX("gpp5", 7, NULL, 0, GPIO_ACTIVE_HIGH | GPIO_OPEN_DRAIN),
		GPIO_LOOKUP_IDX("gpp5", 6, NULL, 1, GPIO_ACTIVE_HIGH | GPIO_OPEN_DRAIN), { }
	},
};
static struct gpiod_lookup_table board_pins = {
	.dev_id = "crown-spen-board", .table = {
		GPIO_LOOKUP("gpm42", 0, "power", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("gpm41", 0, "firm", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("gpa3", 3, "irq", GPIO_ACTIVE_LOW),
		GPIO_LOOKUP("gpa3", 7, "detect", GPIO_ACTIVE_LOW), { }
	},
};
static struct i2c_gpio_platform_data bus_data = { .udelay = 5 };

static void release_pen(void)
{
	present = false;
	input_report_key(input, BTN_TOUCH, 0);
	input_report_key(input, BTN_STYLUS, 0);
	input_report_key(input, BTN_TOOL_PEN, 0);
	input_report_key(input, BTN_TOOL_RUBBER, 0);
	input_report_abs(input, ABS_PRESSURE, 0);
	input_sync(input);
}

static void pen_watchdog(struct work_struct *work)
{
	mutex_lock(&report_lock);
	/* A bounded IRQ drain may leave the line asserted. Recover that queue
	 * in work context instead of waiting for a falling edge that cannot recur. */
	if (active && gpiod_get_value_cansleep(irq_gpio) > 0) {
		recovered_irqs++;
		drain_packets_locked();
	}
	if (present && time_after_eq(jiffies, last_sample + msecs_to_jiffies(300))) {
		release_pen(); idle_releases++;
	}
	mutex_unlock(&report_lock);
}

static void drain_packets_locked(void)
{
	u8 p[14];
	struct crown_pen_point point;
	enum crown_pen_packet_kind kind;
	int ret, drained = 0;
again:
	ret = i2c_master_recv(pen, p, sizeof(p));
	if (ret != sizeof(p)) { errors++; if (registered) release_pen(); goto done; }
	if (!READ_ONCE(active) || !READ_ONCE(registered))
		goto done;
	kind = crown_pen_decode(p, &point);
	if (kind == CROWN_PEN_INVALID) errors++;
	if (kind == CROWN_PEN_RELEASE || kind == CROWN_PEN_INVALID) { release_pen(); goto next; }
	if (kind == CROWN_PEN_IGNORE) goto next;
	input_report_abs(input, ABS_X, point.x);
	input_report_abs(input, ABS_Y, point.y);
	input_report_abs(input, ABS_PRESSURE, point.pressure);
	input_report_abs(input, ABS_DISTANCE, point.distance);
	input_report_key(input, BTN_TOUCH, point.touch);
	input_report_key(input, BTN_STYLUS, point.stylus);
	input_report_key(input, BTN_TOOL_RUBBER, point.eraser);
	input_report_key(input, BTN_TOOL_PEN, !point.eraser);
	input_sync(input); samples++;
	if (point.pressure > max_pressure_seen) max_pressure_seen = point.pressure;
	present = true; last_sample = jiffies;
	mod_delayed_work(system_wq, &release_work, msecs_to_jiffies(300));
next:
	/* IRQ stays low while packets remain. A falling-edge-only single read
	 * can strand the final release behind an earlier coordinate packet. */
	if (gpiod_get_value_cansleep(irq_gpio) > 0) {
		if (++drained < 16) goto again;
		drain_limits++;
		mod_delayed_work(system_wq, &release_work, msecs_to_jiffies(1));
	}
done:
	return;
}

static irqreturn_t pen_event(int number, void *data)
{
	mutex_lock(&report_lock);
	drain_packets_locked();
	mutex_unlock(&report_lock);
	return IRQ_HANDLED;
}

static int pen_open(struct input_dev *dev)
{
	u8 command = 0x2d; /* stock COM_SURVEYEXIT, normal mode only */
	int ret = i2c_master_send(pen, &command, 1);
	if (ret != 1)
		return ret < 0 ? ret : -EIO;
	command = 0x31; /* stock 133 Hz sampling, never COM_FLASH */
	ret = i2c_master_send(pen, &command, 1);
	if (ret != 1)
		return ret < 0 ? ret : -EIO;
	WRITE_ONCE(active, true);
	mod_delayed_work(system_wq, &release_work, msecs_to_jiffies(1));
	return 0;
}

static void pen_close(struct input_dev *dev)
{
	u8 command = 0x30;
	WRITE_ONCE(active, false);
	cancel_delayed_work_sync(&release_work);
	mutex_lock(&report_lock);
	release_pen();
	mutex_unlock(&report_lock);
	i2c_master_send(pen, &command, 1);
}

static void restore_gpio(struct gpio_desc *gpio, int direction, int value)
{
	if (gpio && direction >= 0) {
		if (direction == 0) gpiod_direction_output(gpio, value);
		else gpiod_direction_input(gpio);
	}
}

static int saved_direction(struct gpio_desc *gpio, unsigned int offset)
{
	struct gpio_chip *chip = gpiod_to_chip(gpio);
	u32 function;
	if (chip->get_direction)
		return gpiod_get_direction(gpio);
	/* This kernel's Samsung gpio_chip has no get_direction callback.
	 * Read CON only; all direction writes still use gpiolib. Exact bank
	 * offsets: exynos9810_pin_banks3, pinctrl-exynos-arm64.c (#16). */
	function = readl(pinctrl + offset) & 0xf;
	return function == 0 ? 1 : function == 1 ? 0 : -EOPNOTSUPP;
}

static void cleanup(void)
{
	if (irq >= 0) { free_irq(irq, NULL); irq = -1; }
	cancel_delayed_work_sync(&release_work);
	if (input) {
		if (registered) input_unregister_device(input);
		else input_free_device(input);
	}
	restore_gpio(firm_gpio, old_firm_dir, old_firm);
	restore_gpio(power_gpio, old_power_dir, old_power);
	if (irq_gpio) gpiod_put(irq_gpio);
	if (detect_gpio) gpiod_put(detect_gpio);
	if (firm_gpio) gpiod_put(firm_gpio);
	if (power_gpio) gpiod_put(power_gpio);
	if (pinctrl) iounmap(pinctrl);
	if (self) platform_device_unregister(self);
	if (pen) i2c_unregister_device(pen);
	if (bus_device) platform_device_unregister(bus_device);
	if (tables) { gpiod_remove_lookup_table(&bus_pins); gpiod_remove_lookup_table(&board_pins); }
}

static int __init board_init(void)
{
	struct i2c_adapter *bus;
	u8 query[29], *q = query + 14;
	int ret, attempt;
	if (!of_machine_is_compatible("samsung,crownlte")) return -ENODEV;
	bus = i2c_get_adapter(BUS);
	if (bus) { i2c_put_adapter(bus); return -EBUSY; }
	gpiod_add_lookup_table(&bus_pins); gpiod_add_lookup_table(&board_pins); tables = true;
	bus_device = platform_device_register_data(NULL, "i2c-gpio", BUS, &bus_data, sizeof(bus_data));
	if (IS_ERR(bus_device)) { ret = PTR_ERR(bus_device); bus_device = NULL; goto fail; }
	bus = i2c_get_adapter(BUS);
	if (!bus) { ret = -EPROBE_DEFER; goto fail; }
	pen = i2c_new_dummy_device(bus, 0x56); i2c_put_adapter(bus);
	if (IS_ERR(pen)) { ret = PTR_ERR(pen); pen = NULL; goto fail; }
	self = platform_device_register_simple("crown-spen-board", -1, NULL, 0);
	if (IS_ERR(self)) { ret = PTR_ERR(self); self = NULL; goto fail; }
#define GET_PIN(variable, name, flags) do { \
	variable = gpiod_get(&self->dev, name, flags); \
	if (IS_ERR(variable)) { ret = PTR_ERR(variable); variable = NULL; goto fail; } \
} while (0)
	GET_PIN(power_gpio, "power", GPIOD_ASIS);
	GET_PIN(firm_gpio, "firm", GPIOD_ASIS);
	GET_PIN(irq_gpio, "irq", GPIOD_IN);
	GET_PIN(detect_gpio, "detect", GPIOD_IN);
#undef GET_PIN
	pinctrl = ioremap(0x14220000, 0x1000); if (!pinctrl) { ret = -ENOMEM; goto fail; }
	old_power_dir = saved_direction(power_gpio, 0x240); old_power = gpiod_get_value_cansleep(power_gpio);
	old_firm_dir = saved_direction(firm_gpio, 0x220); old_firm = gpiod_get_value_cansleep(firm_gpio);
	if (old_power_dir < 0 || old_power < 0 || old_firm_dir < 0 || old_firm < 0) { ret = -EIO; goto fail; }
	if (old_firm_dir == 0 && old_firm) { ret = -EBUSY; goto fail; }
	ret = gpiod_direction_output(firm_gpio, 0); if (ret) goto fail;
	ret = gpiod_direction_output(power_gpio, 1); if (ret) goto fail;
	msleep(150);
	for (attempt = 0; attempt < 3; attempt++) {
		ret = i2c_master_recv(pen, query, sizeof(query));
		if (ret == sizeof(query) && q[0] == 0x0f) break;
		msleep(20);
	}
	if (ret != sizeof(query) || q[0] != 0x0f ||
	    ((q[1] << 8) | q[2]) != MAX_X || ((q[3] << 8) | q[4]) != MAX_Y ||
	    ((q[5] << 8) | q[6]) != MAX_PRESSURE) { ret = -ENODEV; goto fail; }
	pr_info("crown-spen: Wacom query firmware=%02x%02x, ranges=%dx%d pressure=%d\n", q[7], q[8], MAX_X, MAX_Y, MAX_PRESSURE);
	input = input_allocate_device(); if (!input) { ret = -ENOMEM; goto fail; }
	input->name = "Crown S Pen W9018"; input->phys = "crown-spen/input0";
	input->id.bustype = BUS_I2C; input->id.vendor = 0x056a;
	input->open = pen_open; input->close = pen_close;
	input_set_capability(input, EV_KEY, BTN_TOOL_PEN);
	input_set_capability(input, EV_KEY, BTN_TOOL_RUBBER);
	input_set_capability(input, EV_KEY, BTN_TOUCH);
	input_set_capability(input, EV_KEY, BTN_STYLUS);
	__set_bit(INPUT_PROP_DIRECT, input->propbit);
	input_set_abs_params(input, ABS_X, 0, MAX_Y, 0, 0);
	input_set_abs_params(input, ABS_Y, 0, MAX_X, 0, 0);
	input_set_abs_params(input, ABS_PRESSURE, 0, MAX_PRESSURE, 0, 0);
	input_set_abs_params(input, ABS_DISTANCE, 0, 255, 0, 0);
	input_abs_set_res(input, ABS_X, 100); input_abs_set_res(input, ABS_Y, 100);
	irq = gpiod_to_irq(irq_gpio); if (irq < 0) { ret = irq; goto fail; }
	ret = request_threaded_irq(irq, NULL, pen_event, IRQF_TRIGGER_FALLING | IRQF_ONESHOT, "crown-spen", NULL);
	if (ret) { irq = -1; goto fail; }
	ret = input_register_device(input); if (ret) goto fail;
	registered = true;
	pr_info("crown-spen: normal-mode tablet input ready\n");
	return 0;
fail:
	cleanup(); return ret;
}
module_init(board_init);
module_exit(cleanup);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("SM-N960F W9018 normal-mode S Pen input");
