# Wraps the vw install staged by packaging/vw/build.sh, which packaging/build.sh
# runs and describes through VW_VERSION, VW_DATE, VW_REV and VW_STAGE.
pkgname=vw
pkgver=${VW_VERSION}.r${VW_DATE}.${VW_REV}
pkgrel=1
pkgdesc="C++23 Wayland widget library with its own Vulkan renderer"
arch=('x86_64' 'aarch64')
url="https://github.com/binarylinuxx/vw"
license=('BSD-3-Clause' 'MIT')
depends=(vulkan-icd-loader freetype2 fontconfig harfbuzz pipewire libxkbcommon cairo pam)
optdepends=('nlohmann-json: building programs against vw'
            'shaderc: vw-shaderc and shaders compiled at run time')
options=('!strip' '!debug')

package() {
  cp -a "$VW_STAGE/." "$pkgdir/"
}
