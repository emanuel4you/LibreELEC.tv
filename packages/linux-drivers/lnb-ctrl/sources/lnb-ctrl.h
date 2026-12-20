#ifndef _LNB_CTRL_H
#define _LNB_CTRL_H

int lnb_ctrl_init(int fe_num);
void lnb_ctrl_exit(int fe_num);
int lnb_ctrl_set_voltage(int fe_num, int voltage);
int lnb_ctrl_enable_high_lnb_voltage(int fe_num, int enable);
int lnb_ctrl_set_current_limiting(int fe_num, int ma);

#endif
