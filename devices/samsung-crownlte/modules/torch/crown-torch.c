// SPDX-License-Identifier: GPL-2.0
/* Crown rear torch: Samsung's GPIO mode on S2MPB02 FLED1. Never drives flash/IR. */
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_data/i2c-gpio.h>
#include <linux/platform_device.h>
static struct platform_device *busdev, *gates;
static struct i2c_client *pmic;
static struct gpio_desc *torch_gpio, *flash_gpio;
static struct led_classdev torch;
static DEFINE_MUTEX(lock);
static u8 old_ctrl, old_current;
static struct gpiod_lookup_table bus_pins = {
 .dev_id="i2c-gpio.95", .table={
  GPIO_LOOKUP_IDX("gpp6",1,NULL,0,GPIO_ACTIVE_HIGH|GPIO_OPEN_DRAIN),
  GPIO_LOOKUP_IDX("gpp6",0,NULL,1,GPIO_ACTIVE_HIGH|GPIO_OPEN_DRAIN), { }
 }
};
/* Stock legacy gpio_direction_output uses physical high for torch-on,
 * irrespective of the GPIO_ACTIVE_LOW flag carried by the Android DT. */
static struct gpiod_lookup_table gate_pins = {
 .dev_id="crown-torch-gates", .table={
  GPIO_LOOKUP("gpg2",4,"torch",GPIO_ACTIVE_HIGH),
  GPIO_LOOKUP("gpg3",5,"flash",GPIO_ACTIVE_HIGH), { }
 }
};
static struct i2c_gpio_platform_data bus_data={.udelay=5};
static int update(u8 reg,u8 mask,u8 value)
{
 int ret=i2c_smbus_read_byte_data(pmic,reg);
 if (ret<0) return ret;
 ret=i2c_smbus_write_byte_data(pmic,reg,(ret&~mask)|(value&mask));
 if (ret<0) return ret;
 ret=i2c_smbus_read_byte_data(pmic,reg);
 return ret<0?ret:((ret&mask)==(value&mask)?0:-EIO);
}
static int set_torch(struct led_classdev *led,enum led_brightness level)
{
 int ret=0;
 mutex_lock(&lock);
 gpiod_set_value_cansleep(torch_gpio,0);
 gpiod_set_value_cansleep(flash_gpio,0);
 if (level) {
  if (level>9) { ret=-EINVAL; goto out; }
  ret=update(0x14,0x0f,level); /* torch 20 mA/code; retain flash current */
  if (!ret) ret=update(0x12,0xc8,0); /* external GPIO, LV disable */
  if (ret) goto out;
  gpiod_set_value_cansleep(torch_gpio,1);
 }
out:mutex_unlock(&lock);return ret;
}
static int __init torch_init(void)
{
 struct i2c_adapter *bus;
 int ret;
 if (!of_machine_is_compatible("samsung,crownlte")) return -ENODEV;
 bus=i2c_get_adapter(95);
 if (bus) { i2c_put_adapter(bus); return -EBUSY; }
 gpiod_add_lookup_table(&bus_pins);
 gpiod_add_lookup_table(&gate_pins);
 busdev=platform_device_register_data(NULL,"i2c-gpio",95,&bus_data,sizeof(bus_data));
 if (IS_ERR(busdev)) { ret=PTR_ERR(busdev);goto err_tables; }
 bus=i2c_get_adapter(95);
 if (!bus) { ret=-ENODEV;goto err_bus; }
 pmic=i2c_new_dummy_device(bus,0x59);i2c_put_adapter(bus);
 if (IS_ERR(pmic)) { ret=PTR_ERR(pmic);goto err_bus; }
 ret=i2c_smbus_read_byte_data(pmic,0x1d);
 if (ret!=0x90) { if(ret>=0)ret=-ENODEV;goto err_client; }
 ret=i2c_smbus_read_byte_data(pmic,0x12);
 if (ret<0)goto err_client;
 if (ret&0xc0) { ret=-EBUSY;goto err_client; }
 old_ctrl=ret;
 ret=i2c_smbus_read_byte_data(pmic,0x14);
 if (ret<0)goto err_client;
 old_current=ret;
 gates=platform_device_register_simple("crown-torch-gates",-1,NULL,0);
 if (IS_ERR(gates)) { ret=PTR_ERR(gates);goto err_client; }
 flash_gpio=gpiod_get(&gates->dev,"flash",GPIOD_OUT_LOW);
 if (IS_ERR(flash_gpio)) { ret=PTR_ERR(flash_gpio);goto err_gates; }
 torch_gpio=gpiod_get(&gates->dev,"torch",GPIOD_OUT_LOW);
 if (IS_ERR(torch_gpio)) { ret=PTR_ERR(torch_gpio);goto err_flash; }
 torch.name="white:torch";
 torch.max_brightness=9;
 torch.flags=LED_CORE_SUSPENDRESUME;
 torch.brightness_set_blocking=set_torch;
 ret=led_classdev_register(&gates->dev,&torch);
 if (ret)goto err_torch;
 pr_info("crown-torch: S2MPB02 rev1 rear torch ready, GPIO control, max180mA\n");
 return 0;
err_torch:gpiod_put(torch_gpio);
err_flash:gpiod_put(flash_gpio);
err_gates:platform_device_unregister(gates);
err_client:i2c_unregister_device(pmic);
err_bus:platform_device_unregister(busdev);
err_tables:gpiod_remove_lookup_table(&gate_pins);gpiod_remove_lookup_table(&bus_pins);return ret;
}
static void __exit torch_exit(void)
{
 led_classdev_unregister(&torch);
 gpiod_set_value_cansleep(torch_gpio,0);
 gpiod_set_value_cansleep(flash_gpio,0);
 update(0x12,0xc8,old_ctrl&~0xc0);
 update(0x14,0x0f,old_current);
 gpiod_put(torch_gpio);gpiod_put(flash_gpio);
 platform_device_unregister(gates);
 i2c_unregister_device(pmic);platform_device_unregister(busdev);
 gpiod_remove_lookup_table(&gate_pins);gpiod_remove_lookup_table(&bus_pins);
}
module_init(torch_init);
module_exit(torch_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Crown rear torch through stock S2MPB02 GPIO path");
