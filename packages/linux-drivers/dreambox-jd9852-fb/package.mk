PKG_NAME="dreambox-jd9852-fb"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain linux"
PKG_NEED_UNPACK="$LINUX_DEPENDS"
PKG_IS_KERNEL_PKG="yes"
PKG_LONGDESC="Dreambox Two JD9852 240x86 Command-Mode Framebuffer (/dev/fb1) & LCDd"

unpack() {
  mkdir -p ${PKG_BUILD}
  cp -r ${PKG_DIR}/sources/* ${PKG_BUILD}/
}

make_target() {
  kernel_make -C $(get_build_dir linux) M=${PKG_BUILD} modules
  ${CC} ${CFLAGS} ${LDFLAGS} -O2 ${PKG_BUILD}/dreambox-lcdd.c -o ${PKG_BUILD}/dreambox-lcdd
}

makeinstall_target() {
  mkdir -p ${INSTALL}/$(get_full_module_dir)/updates
  cp ${PKG_BUILD}/*.ko ${INSTALL}/$(get_full_module_dir)/updates/

  mkdir -p ${INSTALL}/usr/lib/modules-load.d
  echo "dreambox_jd9852_fb" > ${INSTALL}/usr/lib/modules-load.d/dreambox-jd9852-fb.conf

  mkdir -p ${INSTALL}/usr/bin
  cp ${PKG_BUILD}/dreambox-lcdd ${INSTALL}/usr/bin/

  mkdir -p ${INSTALL}/usr/lib/systemd/system
  cp ${PKG_BUILD}/dreambox-lcdd.service ${INSTALL}/usr/lib/systemd/system/
  cp ${PKG_BUILD}/dreambox-boot-progress.service ${INSTALL}/usr/lib/systemd/system/
  cp ${PKG_BUILD}/dreambox-shutdown-led.service ${INSTALL}/usr/lib/systemd/system/

  mkdir -p ${INSTALL}/usr/lib/systemd/system-preset
  printf "enable dreambox-lcdd.service\nenable dreambox-boot-progress.service\nenable dreambox-shutdown-led.service\n" > ${INSTALL}/usr/lib/systemd/system-preset/90-dreambox.preset

  enable_service dreambox-lcdd.service
  enable_service dreambox-boot-progress.service
  enable_service dreambox-shutdown-led.service

  mkdir -p ${INSTALL}/usr/share/kodi/system/userdata
  cp ${PKG_BUILD}/LCD.xml ${INSTALL}/usr/share/kodi/system/userdata/LCD.xml
}
