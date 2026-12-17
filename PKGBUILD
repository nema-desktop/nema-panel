
# Helwan Linux Distro Product
# Maintainer        : Saeed Badreldin (sma Coding Channel)
# Project Name      : Nema Desktop
# Project Repsitory : https://github.com/nema-desktop
# Distro Repsitory  : https://github.com/helwan-linux
# Website           : https://helwan-linux.github.io/helwanlinux/
# E-mail            : helwanlinux@gmail.com

pkgname=nema-panel-git
_pkgname=nema-panel
pkgver=1.0.0.r2.3055710
pkgrel=1

pkgdesc='Lightweight X11 panel for Nema Desktop: taskbar, workspaces, XEmbed/SNI tray, notifications'

arch=('x86_64' 'aarch64')

url='https://github.com/nema-desktop/nema-panel'

license=('custom')

depends=(
  'cairo'
  'libx11'
)

makedepends=(
  'git'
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
  'xorg-setxkbmap: keyboard layouts from panel.conf (kbd_layouts)'
  'systemd: suspend / restart / shutdown via logind'
  'icewm: recommended window manager'
)

source=("${_pkgname}::git+${url}.git")

sha256sums=('SKIP')

pkgver() {
  cd "${_pkgname}"

  local ver

  if ver=$(git describe --long --tags 2>/dev/null); then
    printf '%s\n' "$ver" | sed 's/^v//;s/\([^-]*-g\)/r\1/;s/-/./g'
  else
    printf '1.0.0.r%s.%s' \
      "$(git rev-list --count HEAD)" \
      "$(git rev-parse --short HEAD)"
  fi
}

build() {
  cd "${_pkgname}"

  make PREFIX=/usr
}

check() {
  cd "${_pkgname}"

  ./nema-panel --version
}

package() {
  cd "${_pkgname}"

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

