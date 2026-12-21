PKG_NAME="dreambox-dvb-si2183"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain linux lnb-ctrl dreambox-dvb-fpga"
PKG_NEED_UNPACK="$LINUX_DEPENDS"
PKG_IS_KERNEL_PKG="yes"
PKG_LONGDESC="Dreambox One/Two Dual Si21832 + RDA5816SD + LNBH26 DVB-S/S2 Frontend Driver"

unpack() {
  mkdir -p ${PKG_BUILD}
  cp -r ${PKG_DIR}/sources/* ${PKG_BUILD}/
  cp $(get_build_dir dreambox-dvb-fpga)/dreambox_dvb_fpga.h ${PKG_BUILD}/ 2>/dev/null || \
    cp $(get_build_dir dreambox-dvb-fpga)/dreambox_dvb_fpga.h ${PKG_BUILD}/
}

make_target() {
  cp -f $(get_build_dir dreambox-dvb-fpga)/Module.symvers ${PKG_BUILD}/fpga.symvers
  cp -f $(get_build_dir lnb-ctrl)/Module.symvers ${PKG_BUILD}/lnb.symvers
  kernel_make -C $(get_build_dir linux) M=${PKG_BUILD} KBUILD_EXTRA_SYMBOLS="${PKG_BUILD}/fpga.symvers ${PKG_BUILD}/lnb.symvers" modules
}

makeinstall_target() {
  mkdir -p ${INSTALL}/$(get_full_module_dir)/updates
  cp ${PKG_BUILD}/*.ko ${INSTALL}/$(get_full_module_dir)/updates/

  mkdir -p ${INSTALL}/usr/lib/modules-load.d
  echo "dreambox_dvb_si2183" > ${INSTALL}/usr/lib/modules-load.d/dreambox-dvb-si2183.conf
}
