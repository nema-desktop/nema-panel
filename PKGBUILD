
# Helwan Linux Distro Product
# Maintainer        : Saeed Badreldin (sma Coding Channel)
# Project Name      : Nema Desktop
# Project Repsitory : https://github.com/nema-desktop
# Distro Repsitory  : https://github.com/helwan-linux
# Website           : https://helwan-linux.github.io/helwanlinux/
# E-mail            : helwanlinux@gmail.com

pkgname=nema-panel
_pkgname=nema-panel
pkgver=1.0.0
pkgrel=1

pkgdesc='Lightweight X11 panel for Nema Desktop: taskbar, workspaces, XEmbed/SNI tray, notifications'
conflicts=('nema-panel-git')
replaces=('nema-panel-git')

arch=('x86_64' 'aarch64')

url='https://github.com/nema-desktop/nema-panel'

license=('custom')

depends=(
  'cairo'
  'libx11'
  'xorg-setxkbmap'
  'xkeyboard-config'
)

makedepends=(
  'pkgconf'
)

optdepends=(
  'pango: correct Arabic/complex text shaping in window titles'
  'dbus: notification server and StatusNotifierItem tray'
  'libxinerama: multi-monitor support'
  'wireplumber: volume indicator (wpctl)'
  'libpulse: volume indicator (pactl)'
  'alsa-utils: volume indicator (amixer)'
  'i3lock: screen locking (or xsecurelock / slock)'
  'systemd: suspend / restart / shutdown via logind'
  'icewm: recommended window manager'
)

# Build from this corrected source tree; do not clone the unpatched Git repository.
source=()
sha256sums=()

build() {
  cd "$startdir"

  make PREFIX=/usr
}

check() {
  cd "$startdir"

  ./nema-panel --version
}

package() {
  cd "$startdir"

  make PREFIX=/usr DESTDIR="${pkgdir}" install

  if [ -f LICENSE ]; then
    install -Dm644 LICENSE \
      "${pkgdir}/usr/share/licenses/${pkgname}/LICENSE"
  fi

  if [ -f README.md ]; then
    install -Dm644 README.md \
      "${pkgdir}/usr/share/doc/${pkgname}/README.md"
  fi

  return 0
}

