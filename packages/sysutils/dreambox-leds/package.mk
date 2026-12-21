PKG_NAME="dreambox-leds"
PKG_VERSION="1.0"
PKG_LICENSE="GPL"
PKG_SITE="https://libreelec.tv"
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain"
PKG_LONGDESC="Dreambox One/Two Status LED Boot & Shutdown Services"

makeinstall_target() {
  mkdir -p ${INSTALL}/usr/lib/systemd/system
  cp ${ROOT}/packages/linux-drivers/dreambox-fp-poweroff/sources/dreambox-led-boot.service ${INSTALL}/usr/lib/systemd/system/
  cp ${ROOT}/packages/linux-drivers/dreambox-fp-poweroff/sources/dreambox-led-shutdown.service ${INSTALL}/usr/lib/systemd/system/

  mkdir -p ${INSTALL}/usr/lib/systemd/system-preset
  printf "enable dreambox-led-boot.service\nenable dreambox-led-shutdown.service\n" > ${INSTALL}/usr/lib/systemd/system-preset/89-dreambox-led.preset

  enable_service dreambox-led-boot.service
  enable_service dreambox-led-shutdown.service
}
