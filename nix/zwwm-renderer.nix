{ lib, stdenv, cmake, ninja, pkg-config, zwwm-vlk, glslang, spirv-tools, libpng }:

stdenv.mkDerivation {
  pname = "zwwm-renderer";
  version = lib.strings.trim (builtins.readFile ../.version);

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [ ../.version ../LICENSE ../zwwm-renderer ];
  };
  postUnpack = ''sourceRoot+=/zwwm-renderer'';

  nativeBuildInputs = [ cmake ninja pkg-config ];
  buildInputs = [ glslang spirv-tools ];
  # libpng is in Requires.private, which pkg-config resolves for users too.
  propagatedBuildInputs = [ zwwm-vlk libpng ];
  cmakeFlags = [ "-DBUILD_SHARED_LIBS=ON" ];

  meta = {
    description = "Windows, popups and layers drawn as textures with Vulkan";
    homepage = "https://github.com/zwwmWM/zwwm";
    license = lib.licenses.bsd3;
    maintainers = import ./maintainers.nix;
    platforms = lib.platforms.linux;
  };
}
