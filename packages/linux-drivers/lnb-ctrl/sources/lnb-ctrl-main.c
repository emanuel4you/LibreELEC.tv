#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/mutex.h>
#include <linux/dvb/frontend.h>
#include "lnb-ctrl.h"

#define LNB_CTRL_BUS_NR  0
#define LNB_CTRL_ADDR    0x09
#define LNB_REG_VOLT     0x02
#define LNB_REG_TONE     0x03

static DEFINE_MUTEX(lnb_ctrl_lock);
static struct i2c_adapter *lnb_adap;
static u8 volt_cache[2] = { 0x01, 0x01 };

static int lnb_i2c_read_reg(u8 reg, u8 *val)
{
	struct i2c_msg msgs[2] = {
		{ .addr = LNB_CTRL_ADDR, .flags = 0,        .len = 1, .buf = &reg },
		{ .addr = LNB_CTRL_ADDR, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	int ret;

	if (!lnb_adap)
		return -ENODEV;
	ret = i2c_transfer(lnb_adap, msgs, 2);
	return (ret == 2) ? 0 : (ret < 0 ? ret : -EIO);
}

static int lnb_i2c_write_reg(u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msg = {
		.addr = LNB_CTRL_ADDR, .flags = 0, .len = 2, .buf = buf,
	};
	int ret;

	if (!lnb_adap)
		return -ENODEV;
	ret = i2c_transfer(lnb_adap, &msg, 1);
	return (ret == 1) ? 0 : (ret < 0 ? ret : -EIO);
}

static int lnb_update_nibble(u8 reg, int fe_num, u8 nibble)
{
	int idx = fe_num & 1;
	int shift = idx * 4;
	u8 mask = 0x0f << shift;
	u8 cur = 0, next;
	int ret;

	ret = lnb_i2c_read_reg(reg, &cur);
	if (ret)
		return ret;

	next = (cur & ~mask) | ((nibble & 0x0f) << shift);
	return lnb_i2c_write_reg(reg, next);
}

int lnb_ctrl_init(int fe_num)
{
	int ret = 0;

	mutex_lock(&lnb_ctrl_lock);
	if (!lnb_adap) {
		lnb_adap = i2c_get_adapter(LNB_CTRL_BUS_NR);
		if (!lnb_adap) {
			ret = -ENODEV;
			goto out;
		}
	}
	pr_info("lnb-ctrl: init fe=%d on i2c-%d addr=0x%02x\n",
		fe_num, LNB_CTRL_BUS_NR, LNB_CTRL_ADDR);
out:
	mutex_unlock(&lnb_ctrl_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(lnb_ctrl_init);

void lnb_ctrl_exit(int fe_num)
{
	mutex_lock(&lnb_ctrl_lock);
	pr_info("lnb-ctrl: exit fe=%d\n", fe_num);
	if (lnb_adap) {
		i2c_put_adapter(lnb_adap);
		lnb_adap = NULL;
	}
	mutex_unlock(&lnb_ctrl_lock);
}
EXPORT_SYMBOL_GPL(lnb_ctrl_exit);

int lnb_ctrl_set_voltage(int fe_num, int voltage)
{
	int idx = fe_num & 1;
	u8 nibble;
	int ret;

	if (voltage == SEC_VOLTAGE_13)
		nibble = 0x08;
	else if (voltage == SEC_VOLTAGE_18)
		nibble = 0x00;
	else
		nibble = 0x01;

	mutex_lock(&lnb_ctrl_lock);
	if (!lnb_adap)
		lnb_adap = i2c_get_adapter(LNB_CTRL_BUS_NR);
	ret = lnb_update_nibble(LNB_REG_VOLT, idx, nibble);
	if (!ret)
		volt_cache[idx] = nibble;
	mutex_unlock(&lnb_ctrl_lock);

	pr_info("lnb-ctrl: fe=%d volt=%d nibble=0x%x ret=%d\n",
		fe_num, voltage, nibble, ret);
	return ret;
}
EXPORT_SYMBOL_GPL(lnb_ctrl_set_voltage);

int lnb_ctrl_enable_high_lnb_voltage(int fe_num, int enable)
{
	int idx = fe_num & 1;
	u8 nibble = enable ? 0x00 : volt_cache[idx];
	int ret;

	mutex_lock(&lnb_ctrl_lock);
	if (!lnb_adap)
		lnb_adap = i2c_get_adapter(LNB_CTRL_BUS_NR);
	ret = lnb_update_nibble(LNB_REG_VOLT, idx, nibble);
	if (!ret)
		volt_cache[idx] = nibble;
	mutex_unlock(&lnb_ctrl_lock);

	pr_info("lnb-ctrl: fe=%d high_volt=%d ret=%d\n", fe_num, enable, ret);
	return ret;
}
EXPORT_SYMBOL_GPL(lnb_ctrl_enable_high_lnb_voltage);

int lnb_ctrl_set_current_limiting(int fe_num, int ma)
{
	pr_info("lnb-ctrl: fe=%d current_limit=%d mA (noop)\n", fe_num, ma);
	return 0;
}
EXPORT_SYMBOL_GPL(lnb_ctrl_set_current_limiting);

static int __init lnb_ctrl_module_init(void)
{
	return lnb_ctrl_init(0);
}

static void __exit lnb_ctrl_module_exit(void)
{
	lnb_ctrl_exit(0);
}

module_init(lnb_ctrl_module_init);
module_exit(lnb_ctrl_module_exit);

MODULE_AUTHOR("LibreELEC port");
MODULE_DESCRIPTION("Dreambox LNB control shim for I2C 0x09");
MODULE_LICENSE("GPL");
