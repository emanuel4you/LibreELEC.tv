// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/reboot.h>
#include <linux/leds.h>
#include <linux/mutex.h>

#define AO_RTI_PIN_MUX_REG1     0x14
#define PERIPHS_GPIO_OUT_EN     0x80
#define PERIPHS_GPIO_OUT        0x84

#define UART_WFIFO              0x00
#define UART_CONTROL            0x08
#define UART_STATUS             0x0c
#define UART_REG5               0x10

#define UART_STAT_TX_FULL       BIT(21)
#define UART_CTRL_RST_TX        BIT(16)
#define UART_CTRL_RST_RX        BIT(23)

static void __iomem *uart_base;
static bool is_dreamtwo;
static struct sys_off_handler *sys_off;
static DEFINE_MUTEX(fp_lock);

static unsigned int led_color = 0x0040ff;
module_param(led_color, uint, 0644);
MODULE_PARM_DESC(led_color, "Initial LED RGB color (0xRRGGBB)");

static unsigned int led_brightness = 128;
module_param(led_brightness, uint, 0644);
MODULE_PARM_DESC(led_brightness, "Initial LED brightness (0-255)");

static unsigned int lcd_brightness = 255;
module_param(lcd_brightness, uint, 0644);
MODULE_PARM_DESC(lcd_brightness, "Initial LCD backlight brightness on Dreambox Two (0-255)");

void dreambox_fp_send_tlv(u8 cmd, const u8 *data, u8 len)
{
	u8 buf[32];
	u8 sum1 = 0, sum2 = 0;
	int total, i, timeout;

	mutex_lock(&fp_lock);

	/* Drain any stale bytes from RX FIFO before sending */
	while (!(readl(uart_base + UART_STATUS) & BIT(20)))
		(void)readl(uart_base + 0x04);

	buf[0] = 0x7f;
	buf[1] = cmd;
	buf[2] = len;
	if (len && data)
		memcpy(&buf[3], data, len);

	for (i = 1; i < 3 + len; i++) {
		sum1 = (sum1 + buf[i]) & 0xff;
		sum2 = (sum2 + sum1) & 0xff;
	}
	buf[3 + len] = sum1;
	buf[4 + len] = sum2;

	total = 5 + len;
	while (total & 0x0f)
		buf[total++] = 0x5a;

	for (i = 0; i < total; i++) {
		timeout = 10000;
		while ((readl(uart_base + UART_STATUS) & UART_STAT_TX_FULL) && --timeout)
			cpu_relax();
		writel(buf[i], uart_base + UART_WFIFO);
	}

	/* Wait until TX FIFO is completely shifted out onto the wire */
	timeout = 50000;
	while (!(readl(uart_base + UART_STATUS) & BIT(16)) && --timeout)
		cpu_relax();

	/* Wait up to 30ms for STM32 ACK frame in RX FIFO and drain it */
	for (i = 0; i < 30; i++) {
		usleep_range(1000, 1200);
		if (!(readl(uart_base + UART_STATUS) & BIT(20))) {
			usleep_range(1000, 1200);
			while (!(readl(uart_base + UART_STATUS) & BIT(20)))
				(void)readl(uart_base + 0x04);
			break;
		}
	}

	mutex_unlock(&fp_lock);
}
EXPORT_SYMBOL_GPL(dreambox_fp_send_tlv);

static void dm_fp_apply_led(u32 rgb, u8 brightness)
{
	u8 payload[3];

	payload[0] = (((rgb >> 16) & 0xff) * brightness) / 255;
	payload[1] = (((rgb >> 8) & 0xff) * brightness) / 255;
	payload[2] = ((rgb & 0xff) * brightness) / 255;

	dreambox_fp_send_tlv(0x87, payload, 3);
}

static void dm_fp_led_set(struct led_classdev *cdev, enum led_brightness value)
{
	led_brightness = value;
	dm_fp_apply_led(led_color, value);
}

static ssize_t color_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "0x%06x\n", led_color & 0xffffff);
}

static ssize_t color_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	unsigned int val;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;

	led_color = val & 0xffffff;
	dm_fp_apply_led(led_color, led_brightness);
	return count;
}
static DEVICE_ATTR_RW(color);

static struct attribute *dm_fp_led_attrs[] = {
	&dev_attr_color.attr,
	NULL,
};
ATTRIBUTE_GROUPS(dm_fp_led);

static struct led_classdev dm_fp_led_cdev = {
	.name = "dreambox:status",
	.max_brightness = 255,
	.brightness_set = dm_fp_led_set,
	.groups = dm_fp_led_groups,
};

static void dm_fp_lcd_bl_set(struct led_classdev *cdev, enum led_brightness value)
{
	u8 val = value;

	lcd_brightness = val;
	dreambox_fp_send_tlv(0x8f, &val, 1);
}

static struct led_classdev dm_fp_lcd_cdev = {
	.name = "dreambox:lcd_backlight",
	.max_brightness = 255,
	.brightness_set = dm_fp_lcd_bl_set,
};

static void dm_fp_hw_init(void)
{
	void __iomem *ao_base, *periphs_base;
	u32 val;

	ao_base = ioremap(0xff800000, 0x100);
	if (ao_base) {
		/* Ungate UART_AO_B clock (AO_RTI_GEN_CNTL_REG0 @ 0x4c, BIT(16)) */
		writel(readl(ao_base + 0x4c) | BIT(16), ao_base + 0x4c);
		/* Route GPIOAO_2/3 to UART_AO_B TX/RX */
		val = readl(ao_base + AO_RTI_PIN_MUX_REG1);
		val = (val & 0xffff00ff) | 0x2200;
		writel(val, ao_base + AO_RTI_PIN_MUX_REG1);
		iounmap(ao_base);
	}

	periphs_base = ioremap(0xff634400, 0x100);
	if (periphs_base) {
		/* Reset STM32 frontprocessor via GPIOX_8 (0x80 EN_N, 0x84 OUT) */
		val = readl(periphs_base + PERIPHS_GPIO_OUT) & ~BIT(8);
		writel(val, periphs_base + PERIPHS_GPIO_OUT);
		val = readl(periphs_base + PERIPHS_GPIO_OUT_EN) & ~BIT(8);
		writel(val, periphs_base + PERIPHS_GPIO_OUT_EN);
		mdelay(10);
		val = readl(periphs_base + PERIPHS_GPIO_OUT) | BIT(8);
		writel(val, periphs_base + PERIPHS_GPIO_OUT);
		mdelay(20);
		iounmap(periphs_base);
	}

	/* Enable TX_EN (BIT 12), RX_EN (BIT 13), TWO_WIRE_EN (BIT 15) and reset FIFOs */
	writel(0x1f01, uart_base + UART_REG5);
	val = BIT(12) | BIT(13) | BIT(15);
	writel(val | UART_CTRL_RST_TX | UART_CTRL_RST_RX, uart_base + UART_CONTROL);
	writel(val, uart_base + UART_CONTROL);
	mdelay(20);
}

static int dm_fp_power_off_handler(struct sys_off_data *data)
{
	u8 zero = 0x00;

	pr_info("dreambox-fp: shutting down frontpanel...\n");
	dm_fp_apply_led(0xff0000, 32);
	mdelay(10);

	dreambox_fp_send_tlv(0x51, NULL, 0);
	mdelay(20);

	if (is_dreamtwo) {
		dreambox_fp_send_tlv(0x8f, &zero, 1);
		mdelay(10);
		dreambox_fp_send_tlv(0x8e, &zero, 1);
		mdelay(10);
	}

	dreambox_fp_send_tlv(0x52, NULL, 0);
	mdelay(1000);

	return NOTIFY_DONE;
}

static int __init dm_fp_init(void)
{
	int ret_led, ret_lcd = -ENODEV;

	if (!of_machine_is_compatible("dream,dreambox-one") &&
	    !of_machine_is_compatible("dream,dreambox-two"))
		return -ENODEV;

	is_dreamtwo = of_machine_is_compatible("dream,dreambox-two");

	uart_base = ioremap(0xff804000, 0x18);
	if (!uart_base)
		return -ENOMEM;

	dm_fp_hw_init();

	/* Clear power-on boot counter flags */
	dreambox_fp_send_tlv(0x51, NULL, 0);
	mdelay(20);

	dm_fp_led_cdev.brightness = led_brightness;
	ret_led = led_classdev_register(NULL, &dm_fp_led_cdev);
	if (!ret_led)
		dm_fp_apply_led(led_color, led_brightness);

	if (is_dreamtwo) {
		u8 bl = lcd_brightness;

		dm_fp_lcd_cdev.brightness = bl;
		ret_lcd = led_classdev_register(NULL, &dm_fp_lcd_cdev);
		if (!ret_lcd)
			dreambox_fp_send_tlv(0x8f, &bl, 1);
	}

	sys_off = register_sys_off_handler(SYS_OFF_MODE_POWER_OFF,
					   SYS_OFF_PRIO_FIRMWARE,
					   dm_fp_power_off_handler, NULL);
	if (IS_ERR(sys_off)) {
		if (!ret_lcd)
			led_classdev_unregister(&dm_fp_lcd_cdev);
		if (!ret_led)
			led_classdev_unregister(&dm_fp_led_cdev);
		iounmap(uart_base);
		return PTR_ERR(sys_off);
	}

	return 0;
}

static void __exit dm_fp_exit(void)
{
	unregister_sys_off_handler(sys_off);
	if (is_dreamtwo)
		led_classdev_unregister(&dm_fp_lcd_cdev);
	led_classdev_unregister(&dm_fp_led_cdev);
	if (uart_base)
		iounmap(uart_base);
}

module_init(dm_fp_init);
module_exit(dm_fp_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Dreambox One/Two Frontpanel Poweroff, LED & LCD Backlight Driver");
