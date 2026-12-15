# Maintainer: Nema Desktop <https://github.com/nema-desktop>
pkgname=nema-panel-git
_pkgname=nema-panel
pkgver=1.0.0
pkgrel=1
pkgdesc='Lightweight X11 panel for Nema Desktop: taskbar, workspaces, XEmbed/SNI tray, notifications'
arch=('x86_64' 'aarch64')
url='https://github.com/nema-desktop/nema-panel'
license=('custom') # TODO: replace with the real license (e.g. GPL-3.0-or-later) and add a LICENSE file
depends=('cairo' 'libx11')
makedepends=('git' 'pkgconf')
optdepends=(
  'pango: correct Arabic/complex text shaping in window titles'
  'dbus: notification server and StatusNotifierItem tray'
  'libxinerama: multi-monitor support'
  'wireplumber: volume indicator (wpctl)'
  'libpulse: volume indicator (pactl)'
  'alsa-utils: volume indicator (amixer)'
  'icewm: recommended window manager'
)
provides=("${_pkgname}")
conflicts=("${_pkgname}")
source=("${_pkgname}::git+${url}.git")
sha256sums=('SKIP')

pkgver() {
  cd "${_pkgname}"
  git describe --long --tags 2>/dev/null | sed 's/^v//;s/\([^-]*-g\)/r\1/;s/-/./g' \
    || printf '1.0.0.r%s.%s' "$(git rev-list --count HEAD)" "$(git rev-parse --short HEAD)"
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
  # LICENSE / README are installed only if they exist in the repository
  [ -f LICENSE ] && install -Dm644 LICENSE "${pkgdir}/usr/share/licenses/${pkgname}/LICENSE"
  [ -f README.md ] && install -Dm644 README.md "${pkgdir}/usr/share/doc/${pkgname}/README.md"
  return 0
}
