PKG_NAME="lnb-ctrl"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain linux"
PKG_NEED_UNPACK="$LINUX_DEPENDS"
PKG_IS_KERNEL_PKG="yes"
PKG_SECTION="driver"
PKG_SHORTDESC="Dreambox LNB control shim for I2C 0x09"
PKG_LONGDESC="Out-of-tree kernel module providing lnb_ctrl_* symbols for 7.4 kernel."

unpack() {
  mkdir -p ${PKG_BUILD}
  cp -r ${PKG_DIR}/sources/* ${PKG_BUILD}/
}

make_target() {
  kernel_make -C $(get_build_dir linux) M=${PKG_BUILD} modules
}

makeinstall_target() {
  mkdir -p ${INSTALL}/$(get_full_module_dir)/updates
  cp ${PKG_BUILD}/lnb-ctrl.ko ${INSTALL}/$(get_full_module_dir)/updates/
}
