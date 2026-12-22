{ lib, stdenv, cmake, ninja, pkg-config, zwayland, zwayland-scanner, zwwm-protocols
, libzterm, zw-lang, zwwm-vlk, glslang, pango, harfbuzz, libgbm, libdrm, libxkbcommon }:

stdenv.mkDerivation {
  pname = "zterm";
  version = "0.1.0-dev";
  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [ ../LICENSE ../zterm/CMakeLists.txt ../zterm/shaders ../zterm/src ../zterm/themes ../zterm/config.zw ../zterm/README.md ../packaging/freebsd/FreeBSDPatches.cmake ];
  };
  postUnpack = ''sourceRoot+=/zterm'';
  nativeBuildInputs = [ cmake ninja pkg-config zwayland-scanner glslang ];
  buildInputs = [ zwayland zwwm-protocols libzterm zw-lang zwwm-vlk pango harfbuzz libgbm libdrm libxkbcommon ];
  meta = {
    description = "Experimental GPU-native zwayland terminal";
    homepage = "https://github.com/zwwmWM/zwwm";
    license = lib.licenses.bsd3;
    maintainers = import ./maintainers.nix;
    platforms = lib.platforms.linux;
    mainProgram = "zterm";
  };
}
