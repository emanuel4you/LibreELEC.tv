MODULE := $(src)

I2C_DIR := SKYWORKS_SUPERSET/Si_I2C
DTV_DIR := SKYWORKS_SUPERSET/Si2183
SAT_DIR := SKYWORKS_SUPERSET/SAT
TER_DIR := SKYWORKS_SUPERSET/TER

ccflags-y += -I$(MODULE)
ccflags-y += -I$(MODULE)/$(I2C_DIR)
ccflags-y += -I$(MODULE)/$(DTV_DIR)
ccflags-y += -I$(MODULE)/$(TER_DIR)
ccflags-y += -I$(MODULE)/$(TER_DIR)/Si2141
ccflags-y += -I$(MODULE)/$(TER_DIR)/Si2144
ccflags-y += -I$(MODULE)/$(SAT_DIR)
ccflags-y += -I$(MODULE)/$(SAT_DIR)/RDA5816SD_RDA16110SW
ccflags-y += -I$(MODULE)/$(SAT_DIR)/LNB/LNBH26 -I$(MODULE)/$(SAT_DIR)/Unicable

ccflags-y += -DSILABS_SUPERSET -DFRONT_END_COUNT=2 -DTS_CROSSBAR -DINDIRECT_I2C_CONNECTION
ccflags-y += -DSi2183_B60_COMPATIBLE -DSi2183_B5A_COMPATIBLE -DSi2183_A55_COMPATIBLE -DSi2183_A50_COMPATIBLE -DSi2183_ES_COMPATIBLE
ccflags-y += -DSi2180_B60_COMPATIBLE -DSi2180_A55_COMPATIBLE -DSi2180_A50_COMPATIBLE -DSi2167B_20_COMPATIBLE -DSi2169_30_COMPATIBLE
ccflags-y += -DDEMOD_DVB_T -DDEMOD_DVB_T2 -DDEMOD_DVB_C -DDEMOD_DVB_C2
ccflags-y += -DTERRESTRIAL_FRONT_END -DTER_TUNER_SILABS -DTER_TUNER_Si2141 -DTER_TUNER_Si2144
ccflags-y += -DSi2141_TUNER_COUNT=2 -DSi2144_TUNER_COUNT=2
ccflags-y += -DDEMOD_DVB_S_S2_DSS -DDEMOD_DVB_S2X -DSATELLITE_FRONT_END -DSAT_TUNER_SILABS -DSAT_TUNER_RDA5816SD -DLNBH26_COMPATIBLE -DUNICABLE_COMPATIBLE
ccflags-y += -include linux/string.h -Dstrncpy=strscpy -DLINUX_CUSTOMER_I2C -DNO_WIN32 -DNO_FLOATS_ALLOWED -Wno-unused-variable -Wno-unused-but-set-variable -Wno-missing-prototypes

OBJFILES := $(I2C_DIR)/Silabs_L0_Connection.o \
            $(DTV_DIR)/Si2183_L1_API.o \
            $(DTV_DIR)/Si2183_L1_Commands.o \
            $(DTV_DIR)/Si2183_L1_Properties.o \
            $(DTV_DIR)/Si2183_L2_API.o \
            $(DTV_DIR)/SiLabs_API_L3_Wrapper_TS_Crossbar.o \
            $(DTV_DIR)/SiLabs_API_L3_Wrapper.o \
            $(TER_DIR)/Si2141/Si2141_L1_API.o \
            $(TER_DIR)/Si2141/Si2141_L1_Commands.o \
            $(TER_DIR)/Si2141/Si2141_L1_Properties.o \
            $(TER_DIR)/Si2141/Si2141_Properties_Strings.o \
            $(TER_DIR)/Si2141/Si2141_User_Properties.o \
            $(TER_DIR)/Si2141/Si2141_L2_API.o \
            $(TER_DIR)/SiLabs_TER_Tuner_API.o \
            $(TER_DIR)/Si2144/Si2144_L1_API.o \
            $(TER_DIR)/Si2144/Si2144_L1_Commands.o \
            $(TER_DIR)/Si2144/Si2144_L1_Properties.o \
            $(TER_DIR)/Si2144/Si2144_Properties_Strings.o \
            $(TER_DIR)/Si2144/Si2144_User_Properties.o \
            $(TER_DIR)/Si2144/Si2144_L2_API.o \
            $(SAT_DIR)/RDA5816SD_RDA16110SW/SiLabs_L1_RF_RDA5816SD_API.o \
            $(SAT_DIR)/SiLabs_SAT_Tuner_API.o \
            $(SAT_DIR)/LNB/LNBH26/LNBH26_L1_API.o $(SAT_DIR)/Unicable/SiLabs_Unicable_API.o \
            si2183_fe.o \
            si2183_dev.o

obj-m += dreambox_dvb_si2183.o
dreambox_dvb_si2183-objs := $(OBJFILES)
