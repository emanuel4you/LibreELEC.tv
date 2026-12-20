PKG_NAME="dreambox-dvb-si2183"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain linux lnb-ctrl"
PKG_NEED_UNPACK="$LINUX_DEPENDS"
PKG_IS_KERNEL_PKG="yes"
PKG_LONGDESC="Dreambox One/Two Dual Si21832 + RDA5816SD + LNBH26 DVB Driver"

unpack() {
  mkdir -p ${PKG_BUILD}
  cp -r ${PKG_DIR}/sources/* ${PKG_BUILD}/
}

make_target() {
  kernel_make -C $(get_build_dir linux) M=${PKG_BUILD} modules
}

makeinstall_target() {
  mkdir -p ${INSTALL}/$(get_full_module_dir)/updates
  cp ${PKG_BUILD}/*.ko ${INSTALL}/$(get_full_module_dir)/updates/

  mkdir -p ${INSTALL}/usr/lib/firmware
  cp ${PKG_DIR}/dreamtwo_fpga.bin ${INSTALL}/usr/lib/firmware/

  mkdir -p ${INSTALL}/usr/lib/modules-load.d
  echo "dreambox_dvb_si2183" > ${INSTALL}/usr/lib/modules-load.d/dreambox-dvb-si2183.conf
}
