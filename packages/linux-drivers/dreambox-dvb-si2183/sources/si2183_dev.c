// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Dreambox One / Two Dual Si21832 + RDA5816SD + LNBH26 Frontend Driver
 */

#include <linux/module.h>
#include <linux/i2c.h>
#include <media/dvbdev.h>
#include <media/dvb_frontend.h>

#include "si2183.h"
#include "dreambox_dvb_fpga.h"

static struct dvb_frontend *dream_fe[2];

static int __init dreambox_si2183_init(void)
{
struct dvb_adapter *adap = dreambox_dvb_get_adapter();
struct i2c_adapter *i2c = dreambox_dvb_get_i2c();
int i, ret, registered = 0;

if (!adap || !i2c) {
pr_err("dreambox_dvb_si2183: dreambox_dvb_fpga adapter not ready\n");
return -ENODEV;
}

for (i = 0; i < 2; i++) {
struct si2183_config cfg = {
.frontend_num = i,
.reset_gpiod = NULL,
};

dream_fe[i] = si2183_attach(&cfg, i2c);
if (!dream_fe[i])
continue;

dream_fe[i]->id = i;
ret = dvb_register_frontend(adap, dream_fe[i]);
if (ret < 0) {
dvb_frontend_detach(dream_fe[i]);
dream_fe[i] = NULL;
continue;
}
registered++;
}

if (!registered) {
pr_err("dreambox_dvb_si2183: no Si21832 frontends registered\n");
return -ENODEV;
}

pr_info("dreambox_dvb_si2183: registered %d DVB-S/S2 frontends on /dev/dvb/adapter%d\n",
registered, adap->num);
return 0;
}

static void __exit dreambox_si2183_exit(void)
{
int i;

for (i = 1; i >= 0; i--) {
if (dream_fe[i]) {
dvb_unregister_frontend(dream_fe[i]);
dvb_frontend_detach(dream_fe[i]);
dream_fe[i] = NULL;
}
}
}

module_init(dreambox_si2183_init);
module_exit(dreambox_si2183_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Emanuel Strobel <emanuel.strobel@yahoo.com>");
MODULE_DESCRIPTION("Dreambox One/Two Dual Si21832 + RDA5816SD Frontend Driver");
