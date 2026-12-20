// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Driver for Si2183/Si21832 Frontend on Dreambox One / Two
 * Written by Emanuel Strobel <emanuel@ihad.tv>
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/i2c.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>

#include <media/dvb_frontend.h>
#include "si2183.h"

#include "Silabs_L0_API.h"
#include "SiLabs_API_L3_Wrapper.h"
#include "Si2183_L2_API.h"

struct si2183_priv {
struct dvb_frontend frontend;
int fe_num;
unsigned char cont_tone;
	unsigned char volt_nibble;
	int sat_pol;
};

static struct i2c_adapter *si2183_i2c_adapter;
static struct gpio_desc *si2183_reset_gpiod;
static DEFINE_MUTEX(si2183_i2c_lock);
static bool si2183_hw_initialized;

SILABS_FE_Context FrontEnd_Table[FRONT_END_COUNT];
SILABS_FE_Context *front_end;

static int si2183_reg_read(unsigned char clientAddr, unsigned char reg_index, unsigned char *buffer)
{
struct i2c_msg msg[2] = {
{ .addr = clientAddr, .flags = 0,        .len = 1, .buf = &reg_index },
{ .addr = clientAddr, .flags = I2C_M_RD, .len = 1, .buf = buffer },
};
return i2c_transfer(si2183_i2c_adapter, msg, 2);
}

static int si2183_reg_write(unsigned char clientAddr, unsigned char reg_index, unsigned char new_reg_value)
{
unsigned char buf[2] = { reg_index, new_reg_value };
struct i2c_msg msg = {
.addr = clientAddr, .flags = 0, .len = 2, .buf = buf,
};
return i2c_transfer(si2183_i2c_adapter, &msg, 1);
}

int I2C_ReadBytes(unsigned char clientAddr, unsigned char indexSize,
  signed int iNbBytes, unsigned char *pucDataBuffer)
{
int ret = 0;

if (!si2183_i2c_adapter)
return -ENODEV;

mutex_lock(&si2183_i2c_lock);
if (indexSize == 0) {
struct i2c_msg msg = {
.addr = clientAddr,
.flags = I2C_M_RD,
.len = iNbBytes,
.buf = pucDataBuffer,
};
if (i2c_transfer(si2183_i2c_adapter, &msg, 1) < 1)
ret = -1;
} else {
unsigned char idx[4];
struct i2c_msg msg[2] = {
{ .addr = clientAddr, .flags = 0,        .len = indexSize, .buf = idx },
{ .addr = clientAddr, .flags = I2C_M_RD, .len = iNbBytes,  .buf = pucDataBuffer },
};
if (indexSize > sizeof(idx)) {
mutex_unlock(&si2183_i2c_lock);
return -EINVAL;
}
memcpy(idx, pucDataBuffer, indexSize);
if (i2c_transfer(si2183_i2c_adapter, msg, 2) < 2)
ret = -1;
}
mutex_unlock(&si2183_i2c_lock);
return ret;
}

int I2C_WriteByte(unsigned char clientAddr, unsigned char indexSize,
  signed int iNbBytes, unsigned char *pucDataBuffer)
{
int ret = 0;
struct i2c_msg msg = {
.addr = clientAddr,
.flags = 0,
.len = indexSize + iNbBytes,
.buf = pucDataBuffer,
};

if (!si2183_i2c_adapter)
return -ENODEV;

mutex_lock(&si2183_i2c_lock);
if (i2c_transfer(si2183_i2c_adapter, &msg, 1) < 1)
ret = -1;
mutex_unlock(&si2183_i2c_lock);
return ret;
}

static void si2183_reset(void)
{
if (!si2183_reset_gpiod)
return;
pr_info("si2183_fe: pulsing GPIOA_7 reset (0 -> 100ms -> 1 = release)\n");
gpiod_set_value_cansleep(si2183_reset_gpiod, 0);
msleep(100);
gpiod_set_value_cansleep(si2183_reset_gpiod, 1);
msleep(50);
}

static int si2183_read_status(struct dvb_frontend *fe, enum fe_status *status)
{
struct si2183_priv *priv = fe->demodulator_priv;
SILABS_FE_Context *ctx = &FrontEnd_Table[priv->fe_num];
CUSTOM_Status_Struct st;

memset(&st, 0, sizeof(st));
SiLabs_API_Demod_status(ctx, &st);

if (st.fec_lock == 1)
*status = FE_HAS_SIGNAL | FE_HAS_CARRIER | FE_HAS_VITERBI | FE_HAS_SYNC | FE_HAS_LOCK;
else
*status = FE_HAS_SIGNAL;

return 0;
}

static int si2183_read_ber(struct dvb_frontend *fe, u32 *ber)
{
struct si2183_priv *priv = fe->demodulator_priv;
CUSTOM_Status_Struct st;

memset(&st, 0, sizeof(st));
SiLabs_API_Demod_status(&FrontEnd_Table[priv->fe_num], &st);
*ber = st.ber_count;
return 0;
}

static int si2183_read_signal_strength(struct dvb_frontend *fe, u16 *strength)
{
struct si2183_priv *priv = fe->demodulator_priv;
CUSTOM_Status_Struct st;
int rssi;

memset(&st, 0, sizeof(st));
SiLabs_API_Demod_status(&FrontEnd_Table[priv->fe_num], &st);
rssi = clamp_t(int, st.RSSI + 100, 0, 100);
*strength = (u16)((rssi * 65535) / 100);
return 0;
}

static int si2183_read_snr(struct dvb_frontend *fe, u16 *snr)
{
struct si2183_priv *priv = fe->demodulator_priv;
CUSTOM_Status_Struct st;

memset(&st, 0, sizeof(st));
SiLabs_API_Demod_status(&FrontEnd_Table[priv->fe_num], &st);
*snr = (u16)clamp_t(int, st.c_n_100 * 25, 0, 65535);
return 0;
}

static int si2183_read_ucblocks(struct dvb_frontend *fe, u32 *ucblocks)
{
*ucblocks = 0;
return 0;
}

static int si2183_get_frontend(struct dvb_frontend *fe, struct dtv_frontend_properties *p)
{
return 0;
}

static void lnbh26_update_reg(u8 reg, int fe_num, u8 nibble);
static int si2183_set_frontend(struct dvb_frontend *fe)
{
struct si2183_priv *priv = fe->demodulator_priv;
SILABS_FE_Context *ctx = &FrontEnd_Table[priv->fe_num];
struct dtv_frontend_properties *c = &fe->dtv_property_cache;
int std, bw = 0;
unsigned int sr = 0;

switch (c->delivery_system) {
case SYS_DVBS:
std = SILABS_DVB_S;
sr = c->symbol_rate;
break;
case SYS_DVBS2:
std = SILABS_DVB_S2;
sr = c->symbol_rate;
break;
case SYS_DVBT:
std = SILABS_DVB_T;
bw = c->bandwidth_hz ? c->bandwidth_hz : 8000000;
break;
case SYS_DVBT2:
std = SILABS_DVB_T2;
bw = c->bandwidth_hz ? c->bandwidth_hz : 8000000;
break;
case SYS_DVBC_ANNEX_A:
std = SILABS_DVB_C;
sr = c->symbol_rate;
break;
default:
return -EINVAL;
}

	{
		int lock_ret;
		CUSTOM_Status_Struct st_now;
		memset(&st_now, 0, sizeof(st_now));
			SiLabs_API_TS_Mode(ctx, SILABS_TS_OFF);
			/* Tuner HW init is performed once in si2183_init() */
		if (std == SILABS_DVB_S || std == SILABS_DVB_S2) {
                        if (fe->dtv_property_cache.sectone == SEC_TONE_ON)
                                priv->cont_tone = 1;
                        else if (fe->dtv_property_cache.sectone == SEC_TONE_OFF)
                                priv->cont_tone = ((c->frequency >= 11700000) || (c->frequency >= 1900000 && c->frequency <= 2150000)) ? 1 : 0;
                        else
                                priv->cont_tone = (c->frequency >= 11700000) ? 1 : 0;
                }
lnbh26_update_reg(0x02, priv->fe_num, priv->volt_nibble);
		lnbh26_update_reg(0x03, priv->fe_num, priv->cont_tone ? 0x01 : 0x00);
		msleep(20);
		pr_info("si2183[%d]: pre-lock std=%d freq=%u sr=%u volt_nibble=0x%x tone=%d sectone=%d\n",
		        priv->fe_num, std, c->frequency, sr, priv->volt_nibble, priv->cont_tone, fe->dtv_property_cache.sectone);
		int constel = 0;
			if (std == SILABS_DVB_S2) {
				switch (c->modulation) {
				case PSK_8:    constel = 6; break; /* SILABS_8PSK */
				case QPSK:     constel = 5; break; /* SILABS_QPSK */
				case APSK_16:  constel = 11; break; /* SILABS_16APSK */
				case APSK_32:  constel = 13; break; /* SILABS_32APSK_1 */
				default:       constel = 6; break;
				}
			} else if (std == SILABS_DVB_S) {
				constel = 5; /* SILABS_QPSK */
			}
			lock_ret = SiLabs_API_lock_to_carrier(ctx, std, c->frequency, bw, 0, sr, constel,
			                              SILABS_POLARIZATION_DO_NOT_CHANGE,
			                              SILABS_BAND_DO_NOT_CHANGE,
			                              0, c->stream_id, 0);
			memset(&st_now, 0, sizeof(st_now));
			int st_ret = SiLabs_API_FE_status(ctx, &st_now);
			L0_ErrorMessage();
		pr_info("si2183[%d]: freq=%u sr=%u pol=%d tone=%d -> lock=%d st_ret=%d demod=%d fec=%d cn=%d rssi=%d ifagc=%d err=%s\n",
		        priv->fe_num, c->frequency, sr, priv->sat_pol, priv->cont_tone,
		        lock_ret, st_ret, st_now.demod_lock, st_now.fec_lock,
		        (int)st_now.c_n_100, (int)st_now.RSSI, (int)st_now.IFagc, L0_error_message);
		if (std == SILABS_DVB_S2) {
		        pr_info("si2183[%d]: s2_diag inv=%d afc=%d tmg=%d cr=%d mis=%d isi=%d sr_rb=%u\n",
		                priv->fe_num,
		                (int)st_now.spectral_inversion,
		                (int)st_now.freq_offset,
		                (int)st_now.timing_offset,
		                (int)st_now.code_rate,
		                (int)st_now.sis_mis,
		                (int)st_now.isi_id,
		                st_now.symbol_rate);
		}
	}
return 0;
}

static int si2183_sleep(struct dvb_frontend *fe)
{
struct si2183_priv *priv = fe->demodulator_priv;

SiLabs_API_set_standard(&FrontEnd_Table[priv->fe_num], SILABS_SLEEP);
return 0;
}

static int si2183_init(struct dvb_frontend *fe)
{
if (!si2183_hw_initialized) {
si2183_reset();
Si21662_EVB_Rev1_0_sat_fe0
Si21662_EVB_Rev1_0_sat_fe1
/* Force Si2183_Media() == 2 (SAT, 27MHz) during PowerUpWithPatch! */
FrontEnd_Table[0].Si2183_FE->demod->standard = Si2183_DD_MODE_PROP_MODULATION_DVBS;
FrontEnd_Table[1].Si2183_FE->demod->standard = Si2183_DD_MODE_PROP_MODULATION_DVBS;
FrontEnd_Table[0].Si2183_FE->demod->load_control = 0;
FrontEnd_Table[1].Si2183_FE->demod->load_control = 0;
Si2183_PowerUpWithPatch(FrontEnd_Table[0].Si2183_FE->demod);
Si2183_PowerUpWithPatch(FrontEnd_Table[1].Si2183_FE->demod);
SiLabs_API_switch_to_standard(&FrontEnd_Table[0], SILABS_DVB_S, 1);
SiLabs_API_switch_to_standard(&FrontEnd_Table[1], SILABS_DVB_S, 1);
SiLabs_API_TS_Mode(&FrontEnd_Table[0], SILABS_TS_SERIAL);
SiLabs_API_TS_Mode(&FrontEnd_Table[1], SILABS_TS_SERIAL);
if (FrontEnd_Table[0].Si2183_FE && FrontEnd_Table[0].Si2183_FE->tuner_sat) {
        SiLabs_API_Tuner_I2C_Enable(&FrontEnd_Table[0]);
        SiLabs_SAT_Tuner_HW_Init(FrontEnd_Table[0].Si2183_FE->tuner_sat);
        SiLabs_API_SAT_Tuner_SelectRF(&FrontEnd_Table[0], 0);
        SiLabs_API_Tuner_I2C_Disable(&FrontEnd_Table[0]);
        if (FrontEnd_Table[1].Si2183_FE &&
            FrontEnd_Table[1].Si2183_FE->tuner_sat &&
            FrontEnd_Table[1].Si2183_FE->tuner_sat != FrontEnd_Table[0].Si2183_FE->tuner_sat) {
                SiLabs_API_Tuner_I2C_Enable(&FrontEnd_Table[1]);
                SiLabs_SAT_Tuner_HW_Init(FrontEnd_Table[1].Si2183_FE->tuner_sat);
                SiLabs_API_SAT_Tuner_SelectRF(&FrontEnd_Table[1], 0);
                SiLabs_API_Tuner_I2C_Disable(&FrontEnd_Table[1]);
        }
        msleep(30);
}
si2183_hw_initialized = true;
pr_info("si2183_fe: dual Si21832 B60 + RDA5815M + LNBH26 initialized!\n");
}
return 0;
}

static void lnbh26_update_reg(u8 reg, int fe_num, u8 nibble)
{
u8 val = 0;
int shift = (fe_num & 1) * 4;
u8 mask = 0x0f << shift;

if (si2183_reg_read(0x09, reg, &val) < 0)
    pr_warn("si2183[%d]: lnbh26 read err reg=0x%02x\n", fe_num, reg);
val = (val & ~mask) | ((nibble & 0x0f) << shift);
if (si2183_reg_write(0x09, reg, val) < 0)
    pr_warn("si2183[%d]: lnbh26 write err reg=0x%02x val=0x%02x\n", fe_num, reg, val);
else
    pr_info("si2183[%d]: lnbh26 reg=0x%02x nibble=0x%x shift=%d -> val=0x%02x\n", fe_num, reg, nibble, shift, val);
}

static int si2183_set_tone(struct dvb_frontend *fe, enum fe_sec_tone_mode tone)
{
struct si2183_priv *priv = fe->demodulator_priv;

priv->cont_tone = (tone == SEC_TONE_ON) ? 1 : 0;
/* LNBH26 reg 0x03: 0x01 = 22kHz tone ON (internal), 0x00 = OFF */
lnbh26_update_reg(0x03, priv->fe_num, priv->cont_tone ? 0x01 : 0x00);
return 0;
}

static int si2183_set_voltage(struct dvb_frontend *fe, enum fe_sec_voltage voltage)
{
struct si2183_priv *priv = fe->demodulator_priv;
u8 nibble = 0x00;
int pol = 2;

if (voltage == SEC_VOLTAGE_OFF) {
nibble = 0x01; /* DreamOS lnbh26_set_voltage OFF */
} else if (voltage == SEC_VOLTAGE_13) {
nibble = 0x08; /* DreamOS lnbh26_set_voltage 13V */
pol = 0;
} else if (voltage == SEC_VOLTAGE_18) {
nibble = 0x00; /* DreamOS lnbh26_set_voltage 18V */
pol = 1;
}

priv->volt_nibble = nibble;
	priv->sat_pol = pol;
	lnbh26_update_reg(0x02, priv->fe_num, nibble);
return 0;
}

static int si2183_send_diseqc_msg(struct dvb_frontend *fe, struct dvb_diseqc_master_cmd *cmd)
{
struct si2183_priv *priv = fe->demodulator_priv;
signed int ret;

/* Route Si21832 DSQIN envelope through LNBH26 (reg 0x03 = 0x02), send DiSEqC, restore tone */
lnbh26_update_reg(0x03, priv->fe_num, 0x02);
ret = SiLabs_API_SAT_send_diseqc_sequence(&FrontEnd_Table[priv->fe_num],
    cmd->msg_len, cmd->msg,
    priv->cont_tone, 0, 0, 1);
msleep(20);
lnbh26_update_reg(0x03, priv->fe_num, priv->cont_tone ? 0x01 : 0x00);
if (ret) {
    pr_err("dreambox-dvb-si2183: fe[%d] diseqc_msg failed ret=%d\n", priv->fe_num, ret);
    return -EIO;
}
return 0;
}

static int si2183_send_diseqc_burst(struct dvb_frontend *fe, enum fe_sec_mini_cmd burst)
{
struct si2183_priv *priv = fe->demodulator_priv;
signed int ret;

lnbh26_update_reg(0x03, priv->fe_num, 0x02);
ret = SiLabs_API_SAT_send_diseqc_sequence(&FrontEnd_Table[priv->fe_num],
    0, NULL, priv->cont_tone, 1,
    (burst == SEC_MINI_B) ? 1 : 0, 1);
msleep(20);
lnbh26_update_reg(0x03, priv->fe_num, priv->cont_tone ? 0x01 : 0x00);
if (ret) {
    pr_err("dreambox-dvb-si2183: fe[%d] diseqc_burst failed ret=%d\n", priv->fe_num, ret);
    return -EIO;
}
return 0;
}

static void si2183_release(struct dvb_frontend *fe)
{
kfree(fe->demodulator_priv);
}

static const struct dvb_frontend_ops si2183_qpsk_ops = {
.delsys = { SYS_DVBS, SYS_DVBS2 },
.info = {
.name                   = "Dreambox Si21832 DVB-S/S2 (RDA5816SD)",
.frequency_min_hz       = 950 * MHz,
.frequency_max_hz       = 2150 * MHz,
.frequency_stepsize_hz  = 250 * kHz,
.frequency_tolerance_hz = 29500 * kHz,
.symbol_rate_min        = 1000000,
.symbol_rate_max        = 45000000,
.caps = FE_CAN_INVERSION_AUTO | FE_CAN_FEC_1_2 | FE_CAN_FEC_2_3 |
FE_CAN_FEC_3_4 | FE_CAN_FEC_5_6 | FE_CAN_FEC_6_7 |
FE_CAN_FEC_7_8 | FE_CAN_FEC_AUTO | FE_CAN_QPSK |
FE_CAN_2G_MODULATION | FE_CAN_MULTISTREAM,
},
.release              = si2183_release,
.init                 = si2183_init,
.sleep                = si2183_sleep,
.set_frontend         = si2183_set_frontend,
.get_frontend         = si2183_get_frontend,
.read_status          = si2183_read_status,
.read_ber             = si2183_read_ber,
.read_signal_strength = si2183_read_signal_strength,
.read_snr             = si2183_read_snr,
.read_ucblocks        = si2183_read_ucblocks,
.set_voltage          = si2183_set_voltage,
.set_tone             = si2183_set_tone,
.diseqc_send_master_cmd = si2183_send_diseqc_msg,
.diseqc_send_burst    = si2183_send_diseqc_burst,
};

static const struct dvb_frontend_ops si2183_qam_ops = {
.delsys = { SYS_DVBT, SYS_DVBT2, SYS_DVBC_ANNEX_A },
.info = {
.name                  = "Dreambox Si21832 DVB-T/T2/C",
.frequency_min_hz      = 48 * MHz,
.frequency_max_hz      = 870 * MHz,
.frequency_stepsize_hz = 62500,
.symbol_rate_min       = 1000000,
.symbol_rate_max       = 7200000,
.caps = FE_CAN_FEC_1_2 | FE_CAN_FEC_2_3 | FE_CAN_FEC_3_4 |
FE_CAN_FEC_5_6 | FE_CAN_FEC_7_8 | FE_CAN_FEC_AUTO |
FE_CAN_QPSK | FE_CAN_QAM_16 | FE_CAN_QAM_32 |
FE_CAN_QAM_64 | FE_CAN_QAM_128 | FE_CAN_QAM_256 |
FE_CAN_QAM_AUTO | FE_CAN_TRANSMISSION_MODE_AUTO |
FE_CAN_GUARD_INTERVAL_AUTO | FE_CAN_HIERARCHY_AUTO |
FE_CAN_MUTE_TS | FE_CAN_2G_MODULATION | FE_CAN_MULTISTREAM,
},
.release              = si2183_release,
.init                 = si2183_init,
.sleep                = si2183_sleep,
.set_frontend         = si2183_set_frontend,
.get_frontend         = si2183_get_frontend,
.read_status          = si2183_read_status,
.read_ber             = si2183_read_ber,
.read_signal_strength = si2183_read_signal_strength,
.read_snr             = si2183_read_snr,
.read_ucblocks        = si2183_read_ucblocks,
};

struct dvb_frontend *si2183_attach(const struct si2183_config *config, struct i2c_adapter *i2c)
{
struct si2183_priv *priv;
int is_sat;

si2183_i2c_adapter = i2c;
if (config->reset_gpiod)
si2183_reset_gpiod = config->reset_gpiod;

priv = kzalloc(sizeof(*priv), GFP_KERNEL);
if (!priv)
return NULL;

priv->fe_num = config->frontend_num;

is_sat = si2183_reg_write(0x09, 0x00, 0x01);
if (is_sat >= 0) {
pr_info("si2183_fe: LNBH26 @0x09 detected -> DVB-S/S2 frontend[%d]\n", priv->fe_num);
memcpy(&priv->frontend.ops, &si2183_qpsk_ops, sizeof(struct dvb_frontend_ops));
} else {
pr_info("si2183_fe: no LNB @0x09 -> DVB-T/T2/C frontend[%d]\n", priv->fe_num);
memcpy(&priv->frontend.ops, &si2183_qam_ops, sizeof(struct dvb_frontend_ops));
}

priv->frontend.demodulator_priv = priv;
return &priv->frontend;
}
