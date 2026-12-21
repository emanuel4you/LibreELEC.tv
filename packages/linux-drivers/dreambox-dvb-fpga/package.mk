PKG_NAME="dreambox-dvb-fpga"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain linux dreambox-fp-poweroff"
PKG_NEED_UNPACK="$LINUX_DEPENDS"
PKG_IS_KERNEL_PKG="yes"
PKG_LONGDESC="Dreambox One/Two Xilinx FPGA TS-MUX & G12B Hardware TS Demux Driver"

unpack() {
  mkdir -p ${PKG_BUILD}
  cp -r ${PKG_DIR}/sources/* ${PKG_BUILD}/
}

make_target() {
  cp -f $(get_build_dir dreambox-fp-poweroff)/Module.symvers ${PKG_BUILD}/fp.symvers
  kernel_make -C $(get_build_dir linux) M=${PKG_BUILD} KBUILD_EXTRA_SYMBOLS=${PKG_BUILD}/fp.symvers modules
}

makeinstall_target() {
  mkdir -p ${INSTALL}/$(get_full_module_dir)/updates
  cp ${PKG_BUILD}/*.ko ${INSTALL}/$(get_full_module_dir)/updates/

  mkdir -p ${INSTALL}/$(get_full_firmware_dir)
  cp ${PKG_DIR}/dreamtwo_fpga.bin ${INSTALL}/$(get_full_firmware_dir)/

  mkdir -p ${INSTALL}/usr/lib/modules-load.d
  echo "dreambox_dvb_fpga" > ${INSTALL}/usr/lib/modules-load.d/dreambox-dvb-fpga.conf

  mkdir -p ${INSTALL}/usr/lib/modprobe.d
  echo "softdep brcmfmac pre: dreambox_dvb_fpga" > ${INSTALL}/usr/lib/modprobe.d/dreambox-dvb-fpga.conf
}
