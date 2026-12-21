/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _DREAMBOX_DVB_FPGA_H_
#define _DREAMBOX_DVB_FPGA_H_

#include <linux/types.h>
#include <linux/i2c.h>
#include <media/dvbdev.h>

extern void dreambox_fp_send_tlv(u8 cmd, const u8 *data, u8 len);

struct dvb_adapter *dreambox_dvb_get_adapter(void);
struct i2c_adapter *dreambox_dvb_get_i2c(void);
bool dreambox_fpga_is_ready(void);
int dreambox_fpga_writereg(u8 reg, u8 val);
int dreambox_fpga_readreg(u8 reg, u8 *val);

#endif /* _DREAMBOX_DVB_FPGA_H_ */
