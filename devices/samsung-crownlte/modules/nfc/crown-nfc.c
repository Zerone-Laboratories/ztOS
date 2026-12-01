// SPDX-License-Identifier: GPL-2.0-only
/* Crown S3NRN82 NCI transport. No bootloader mode or firmware download.
 * Wiring: original SM-N960F DT, sec-nfc@27 on HSI2C 108e0000.
 * LDO38: Samsung s2mps18.c/private.h (700 mV + 44 * 25 mV).
 * Clock: cal-if/exynos9810/clkout_exynos9810.c and ra_enable_clkout:
 * PMU + a0c, TCXO select 0, enable bit 0 is ACTIVE LOW.
 * Reference kernel: Lineage universal9810 5a2dd7d6f3a05168d2f1303c3b29e9e9fa39b781.
 */
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_data/i2c-gpio.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/uaccess.h>

extern int s9p_acpm_pmic_read(u8 reg, u8 *val);
extern int s9p_acpm_pmic_write(u8 reg, u8 val);
extern int s9p_acpm_pmic_update(u8 reg, u8 val, u8 mask);
extern bool s9p_acpm_is_ready(void);

#define BUS 97
#define NFC_ADDRESS 0x27
#define LDO38 0x6f
#define LDO_1P8_ON 0xec
#define OUT1 0x05
#define CFG1 0x0d
#define VEN BIT(3) /* PCAL6524 pin 11, SEC_NFC_PW_ON=0 (active low) */
#define FIRM BIT(1) /* PCAL6524 pin 9 */
#define OWN_PINS (VEN | FIRM)
#define CLOCK_MASK 0x3f01
#define MAX_PACKET 258
#define NFC_POWER _IO('N', 1)

static DEFINE_MUTEX(lock);
static DECLARE_WAIT_QUEUE_HEAD(rx_wait);
static atomic_t opened = ATOMIC_INIT(0), ready = ATOMIC_INIT(0);
static struct platform_device *bus_device, *self;
static struct device *exp_device;
static struct i2c_client *expander, *nfc;
static struct gpio_desc *irq_gpio, *clkreq_gpio;
static void __iomem *pmu;
static int irq = -1;
static bool misc_registered, powered, snapshot, tables_registered;
static u8 old_out, old_cfg, old_ldo;
static u32 old_clock;

static struct gpiod_lookup_table bus_pins = {
	.dev_id = "i2c-gpio.97",
	.table = {
		GPIO_LOOKUP_IDX("gpp5", 1, NULL, 0, GPIO_ACTIVE_HIGH | GPIO_OPEN_DRAIN),
		GPIO_LOOKUP_IDX("gpp5", 0, NULL, 1, GPIO_ACTIVE_HIGH | GPIO_OPEN_DRAIN),
		{ }
	},
};
static struct gpiod_lookup_table input_pins = {
	.dev_id = "crown-nfc-board",
	.table = {
		GPIO_LOOKUP("gpa1", 2, "irq", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("gpa2", 6, "clkreq", GPIO_ACTIVE_HIGH),
		{ }
	},
};
static struct i2c_gpio_platform_data bus_data = { .udelay = 5 };

static int exp_update(u8 reg, u8 value)
{
	int old = i2c_smbus_read_byte_data(expander, reg);
	if (old < 0)
		return old;
	return i2c_smbus_write_byte_data(expander, reg, (old & ~OWN_PINS) | (value & OWN_PINS));
}

static void restore_power(void)
{
	int ret = 0;
	if (snapshot) {
		ret |= exp_update(OUT1, VEN); /* power off before restoring the rail */
		msleep(20);
		ret |= s9p_acpm_pmic_write(LDO38, old_ldo);
		writel((readl(pmu + 0xa0c) & ~CLOCK_MASK) | (old_clock & CLOCK_MASK), pmu + 0xa0c);
		ret |= exp_update(OUT1, old_out);
		ret |= exp_update(CFG1, old_cfg);
		if (ret)
			pr_err("crown-nfc: power restoration error %d\n", ret);
	}
	snapshot = false;
	powered = false;
	atomic_set(&ready, 0);
	wake_up_interruptible(&rx_wait);
}

static int set_power(bool on)
{
	int value, ret;
	u8 check;
	if (!on) {
		restore_power();
		return 0;
	}
	if (powered)
		return 0;
	value = i2c_smbus_read_byte_data(expander, OUT1);
	if (value < 0)
		return value;
	old_out = value;
	value = i2c_smbus_read_byte_data(expander, CFG1);
	if (value < 0)
		return value;
	old_cfg = value;
	if (!(old_cfg & FIRM) && (old_out & FIRM) && !(old_cfg & VEN) && !(old_out & VEN))
		return -EBUSY; /* do not interrupt a powered firmware-mode strap */
	ret = s9p_acpm_pmic_read(LDO38, &old_ldo);
	if (ret)
		return -EIO;
	old_clock = readl(pmu + 0xa0c);
	snapshot = true;
	ret = exp_update(OUT1, VEN); /* stock SEC_NFC_PW_OFF=1, FIRM low */
	if (!ret)
		ret = exp_update(CFG1, 0);
	if (!ret)
		ret = s9p_acpm_pmic_update(LDO38, LDO_1P8_ON, 0xff);
	if (!ret)
		ret = s9p_acpm_pmic_read(LDO38, &check);
	if (ret || check != LDO_1P8_ON)
		goto fail;
	/* Stock OSC_NFC: 26 MHz TCXO, selector 0, active-low enable. */
	writel(readl(pmu + 0xa0c) & ~CLOCK_MASK, pmu + 0xa0c);
	msleep(150);
	ret = exp_update(OUT1, 0); /* active-low VEN; FIRM low at power-on */
	if (ret)
		goto fail;
	msleep(150);
	/* Stock SEC_NFC_WAKEUP reuses FIRM after normal-mode boot. This is
	 * raised only after VEN is already active; never a bootloader strap. */
	ret = exp_update(OUT1, FIRM);
	if (ret)
		goto fail;
	msleep(20);
	pr_info("crown-nfc: normal boot OUT1=%02x CFG1=%02x IN1=%02x LDO38=%02x CLKOUT1=%08x clkreq=%d irq=%d\n",
		i2c_smbus_read_byte_data(expander, OUT1),
		i2c_smbus_read_byte_data(expander, CFG1),
		i2c_smbus_read_byte_data(expander, 0x01), check,
		readl(pmu + 0xa0c), gpiod_get_value_cansleep(clkreq_gpio),
		gpiod_get_value_cansleep(irq_gpio));
	powered = true;
	atomic_set(&ready, gpiod_get_value_cansleep(irq_gpio) > 0);
	return 0;
fail:
	restore_power();
	return ret < 0 ? ret : -EIO;
}

static irqreturn_t rx_irq(int number, void *data)
{
	atomic_set(&ready, 1);
	wake_up_interruptible(&rx_wait);
	return IRQ_HANDLED;
}

static int nfc_open(struct inode *inode, struct file *file)
{
	return atomic_cmpxchg(&opened, 0, 1) ? -EBUSY : nonseekable_open(inode, file);
}

static int nfc_release(struct inode *inode, struct file *file)
{
	mutex_lock(&lock);
	restore_power();
	mutex_unlock(&lock);
	atomic_set(&opened, 0);
	return 0;
}

static long nfc_ioctl(struct file *file, unsigned int command, unsigned long arg)
{
	int ret;
	if (command != NFC_POWER || arg > 1)
		return -EINVAL;
	mutex_lock(&lock);
	ret = set_power(arg);
	mutex_unlock(&lock);
	return ret;
}

static __poll_t nfc_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &rx_wait, wait);
	if (!READ_ONCE(powered))
		return EPOLLHUP;
	if (atomic_read(&ready) || gpiod_get_value_cansleep(irq_gpio) > 0)
		return EPOLLIN | EPOLLRDNORM;
	return 0;
}

static ssize_t nfc_read(struct file *file, char __user *buffer, size_t count, loff_t *offset)
{
	u8 packet[MAX_PACKET];
	int ret, length;
	if (count < MAX_PACKET)
		return -EINVAL;
	if (!atomic_read(&ready) && gpiod_get_value_cansleep(irq_gpio) <= 0) {
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible_timeout(rx_wait,
			atomic_read(&ready) || !READ_ONCE(powered), msecs_to_jiffies(1000));
		if (ret <= 0)
			return ret < 0 ? ret : -EAGAIN;
	}
	if (mutex_lock_interruptible(&lock))
		return -ERESTARTSYS;
	if (!powered) { ret = -EIO; goto out; }
	ret = i2c_master_recv(nfc, packet, 3);
	if (ret != 3) { ret = ret < 0 ? ret : -EIO; goto out; }
	length = packet[2];
	if (length) {
		ret = i2c_master_recv(nfc, packet + 3, length);
		if (ret != length) { ret = ret < 0 ? ret : -EIO; goto out; }
	}
	atomic_set(&ready, gpiod_get_value_cansleep(irq_gpio) > 0);
	ret = copy_to_user(buffer, packet, length + 3) ? -EFAULT : length + 3;
out:
	mutex_unlock(&lock);
	return ret;
}

static ssize_t nfc_write(struct file *file, const char __user *buffer, size_t count, loff_t *offset)
{
	u8 packet[MAX_PACKET];
	int ret;
	if (count < 3 || count > sizeof(packet))
		return -EINVAL;
	if (copy_from_user(packet, buffer, count))
		return -EFAULT;
	if (packet[2] + 3 != count || ((packet[0] & 0xe0) != 0 && (packet[0] & 0xe0) != 0x20))
		return -EINVAL;
	if ((packet[0] & 0xe0) == 0x20 && (packet[0] & 0xf) > 1) {
		/* Samsung N7+ normal startup: AP-direct 26 MHz (stock config 0x12).
		 * Only clock selection and RF-version READ; no RF table/FW writes.
		 * halimpl/src/hal_nci.cc, Lineage slsi_nfc 88490b4408246e6c. */
		if ((packet[0] & 0xf) != 0xf ||
		    !((packet[1] == 0x28 && count == 4 && packet[3] == 0x12) ||
		      (packet[1] == 0x24 && count == 3)))
			return -EPERM;
	}
	if (mutex_lock_interruptible(&lock))
		return -ERESTARTSYS;
	ret = powered ? i2c_master_send(nfc, packet, count) : -EIO;
	mutex_unlock(&lock);
	return ret >= 0 && ret != count ? -EIO : ret;
}

static const struct file_operations ops = {
	.owner = THIS_MODULE, .open = nfc_open, .release = nfc_release,
	.unlocked_ioctl = nfc_ioctl, .read = nfc_read, .write = nfc_write,
	.poll = nfc_poll,
};
static struct miscdevice misc = { .minor = MISC_DYNAMIC_MINOR,
	.name = "crown_nfc", .fops = &ops, .mode = 0600 };

static void cleanup(void)
{
	if (misc_registered)
		misc_deregister(&misc);
	if (snapshot)
		restore_power();
	if (irq >= 0)
		free_irq(irq, NULL);
	if (irq_gpio)
		gpiod_put(irq_gpio);
	if (clkreq_gpio)
		gpiod_put(clkreq_gpio);
	if (self)
		platform_device_unregister(self);
	if (nfc)
		i2c_unregister_device(nfc);
	if (bus_device)
		platform_device_unregister(bus_device);
	if (tables_registered) {
		gpiod_remove_lookup_table(&input_pins);
		gpiod_remove_lookup_table(&bus_pins);
	}
	if (pmu)
		iounmap(pmu);
	if (exp_device)
		put_device(exp_device);
}

static int __init board_init(void)
{
	struct i2c_adapter *bus;
	u8 ldo;
	int ret;
	if (!of_machine_is_compatible("samsung,crownlte") || !s9p_acpm_is_ready())
		return -ENODEV;
	exp_device = bus_find_device_by_name(&i2c_bus_type, NULL, "96-0022");
	if (!exp_device)
		return -EPROBE_DEFER;
	expander = i2c_verify_client(exp_device);
	if (!expander) { ret = -ENODEV; goto fail; }
	pmu = ioremap(0x14060000, 0x1000);
	if (!pmu) { ret = -ENOMEM; goto fail; }
	ret = s9p_acpm_pmic_read(LDO38, &ldo);
	if (ret) { ret = -EIO; goto fail; }
	pr_info("crown-nfc: read-only initial LDO38=%02x CLKOUT1=%08x; no RF enabled\n", ldo, readl(pmu + 0xa0c));
	gpiod_add_lookup_table(&bus_pins);
	gpiod_add_lookup_table(&input_pins);
	tables_registered = true;
	bus = i2c_get_adapter(BUS);
	if (bus) { i2c_put_adapter(bus); ret = -EBUSY; goto fail; }
	bus_device = platform_device_register_data(NULL, "i2c-gpio", BUS, &bus_data, sizeof(bus_data));
	if (IS_ERR(bus_device)) { ret = PTR_ERR(bus_device); bus_device = NULL; goto fail; }
	bus = i2c_get_adapter(BUS);
	if (!bus) { ret = -EPROBE_DEFER; goto fail; }
	nfc = i2c_new_dummy_device(bus, NFC_ADDRESS);
	i2c_put_adapter(bus);
	if (IS_ERR(nfc)) { ret = PTR_ERR(nfc); nfc = NULL; goto fail; }
	self = platform_device_register_simple("crown-nfc-board", -1, NULL, 0);
	if (IS_ERR(self)) { ret = PTR_ERR(self); self = NULL; goto fail; }
	irq_gpio = gpiod_get(&self->dev, "irq", GPIOD_IN);
	if (IS_ERR(irq_gpio)) { ret = PTR_ERR(irq_gpio); irq_gpio = NULL; goto fail; }
	clkreq_gpio = gpiod_get(&self->dev, "clkreq", GPIOD_IN);
	if (IS_ERR(clkreq_gpio)) { ret = PTR_ERR(clkreq_gpio); clkreq_gpio = NULL; goto fail; }
	irq = gpiod_to_irq(irq_gpio);
	if (irq < 0) { ret = irq; goto fail; }
	ret = request_irq(irq, rx_irq, IRQF_TRIGGER_RISING, "crown-nfc", NULL);
	if (ret) { irq = -1; goto fail; }
	ret = misc_register(&misc);
	if (ret)
		goto fail;
	misc_registered = true;
	pr_info("crown-nfc: NCI transport ready; irq=%d, clkreq=%d; firmware mode disabled\n",
		irq, gpiod_get_value_cansleep(clkreq_gpio));
	return 0;
fail:
	cleanup();
	return ret;
}
module_init(board_init);
module_exit(cleanup);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("SM-N960F S3NRN82 normal-NCI transport, no firmware mode");
