PKG_NAME="dreambox-fp-poweroff"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain linux"
PKG_NEED_UNPACK="$LINUX_DEPENDS"
PKG_IS_KERNEL_PKG="yes"
PKG_LONGDESC="Dreambox One/Two Frontpanel Poweroff Driver"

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

  mkdir -p ${INSTALL}/usr/lib/modules-load.d
  echo "dreambox_fp_poweroff" > ${INSTALL}/usr/lib/modules-load.d/dreambox-fp-poweroff.conf
}
