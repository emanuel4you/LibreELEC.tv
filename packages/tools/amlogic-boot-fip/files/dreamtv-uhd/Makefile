O ?= .
TMP ?= .
BL33 ?=
COMPRESS_LZ4 ?= 0
QEMU_LD_PREFIX ?= /usr/x86_64-linux-gnu/

ifeq ($(COMPRESS_LZ4),0)
	BL33_ARGS :=
else
	BL33_ARGS := --compress lz4
endif

UNAME_M := $(shell uname -m)
ifneq ($(UNAME_M),x86_64)
	QEMU = qemu-x86_64 -L $(QEMU_LD_PREFIX)
endif

AML_ENCRYPT ?= ../u200/aml_encrypt_g12a

.PHONY: clean distclean
all: ${O}/u-boot.bin

clean:
	rm -f ${TMP}/bl33.bin.enc

distclean: clean
	rm -f ${O}/u-boot.bin ${O}/u-boot.bin.sd.bin ${O}/u-boot.bin.usb.bl2 ${O}/u-boot.bin.usb.tpl

${TMP}/bl33.bin.enc: ${BL33}
	${QEMU} ${AML_ENCRYPT} --bl3sig --input ${BL33} --output ${TMP}/bl33.bin.enc --level v3 --type bl33 ${BL33_ARGS}

${O}/u-boot.bin: ${TMP}/bl33.bin.enc
	${QEMU} ${AML_ENCRYPT} --bootmk --output ${O}/u-boot.bin --level v3 \
		--bl2 bl2.sign --bl30 bl30.enc \
		--bl31 bl31.enc --bl33 ${TMP}/bl33.bin.enc \
		--ddrfw1 ddr4_1d.fw --ddrfw2 ddr4_2d.fw --ddrfw3 ddr3_1d.fw \
		--ddrfw4 piei.fw --ddrfw5 lpddr4_1d.fw --ddrfw6 lpddr4_2d.fw \
		--ddrfw7 diag_lpddr4.fw --ddrfw8 aml_ddr.fw --ddrfw9 lpddr3_1d.fw
