{ lib
, stdenv
, self
, xwaylandSupport ? true
, cmake
, ninja
, pkg-config
, makeWrapper
, dbus
, fontconfig
, freetype
, vulkan-headers
, vulkan-loader
, glslang
, spirv-tools
, libdrm
, libgbm
, libinput
, libpng
, libxkbcommon
, libX11
, libXau
, libXcursor
, libXdmcp
, libxcb
, pipewire
, seatd
, shaderc
, systemdLibs
, vw
, xdg-desktop-portal
, xdg-desktop-portal-gtk
, xorgproto
, xwayland
}:

stdenv.mkDerivation {
  pname = "zwwm";
  version = lib.strings.trim (builtins.readFile ../.version);

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../CMakeLists.txt
      ../.version
      ../README.md
      ../CONFIG.md
      ../PLUGINS.md
      ../CHANGELOG.md
      ../CONTRIBUTING.md
      ../LICENSE
      ../THIRD_PARTY.md
      ../zwwm-session
      ../xdg-desktop-portal-zwwm
      ../zwwm-ui
      ../zwwm-screenshot
      ../zw-lang
      ../zwayland-scanner
      ../zwayland
      ../zwwm-vlk
      ../zwwm-protocols
      ../zwwm-renderer
      ../zwwm
      ../zwwmctl
      ../packaging/freebsd/FreeBSDPatches.cmake
    ];
  };

  # shaderc: glslc, which vw-shaderc runs for zwwm-ui's shader.
  nativeBuildInputs = [ cmake ninja pkg-config makeWrapper shaderc ];

  buildInputs = [
    dbus
    fontconfig
    freetype
    vulkan-headers
    vulkan-loader
    glslang
    spirv-tools
    libdrm
    libgbm
    libinput
    libpng
    libxkbcommon
    libXcursor
    pipewire
    seatd
    systemdLibs
    vw
    xdg-desktop-portal
    # Qt used to bring these in: Xcursor.h includes Xlib.h, xcursor.pc needs xproto,
    # xcb.pc needs xau and xdmcp.
    libX11
    xorgproto
  ] ++ lib.optionals xwaylandSupport [ libxcb libXau libXdmcp ];

  cmakeFlags = [
    (lib.cmakeBool "XWAYLAND_ENABLE" xwaylandSupport)
  ];

  postFixup = ''
    wrapProgram "$out/bin/zwwm-session" \
      --prefix PATH : "$out/bin:${lib.makeBinPath ([ dbus xdg-desktop-portal xdg-desktop-portal-gtk ] ++ lib.optional xwaylandSupport xwayland)}" \
      --prefix XDG_DATA_DIRS : "$out/share" \
      --prefix NIX_XDG_DESKTOP_PORTAL_DIR : "$out/share/xdg-desktop-portal/portals"
    substituteInPlace "$out/share/wayland-sessions/zwwm.desktop" \
      --replace-fail "Exec=zwwm-session" "Exec=$out/bin/zwwm-session"
    substituteInPlace "$out/share/dbus-1/services/org.freedesktop.impl.portal.desktop.zwwm.service" \
      --replace-fail "Exec=xdg-desktop-portal-zwwm" "Exec=$out/bin/xdg-desktop-portal-zwwm"
  '';

  passthru = {
    inherit xwaylandSupport;
    providedSessions = [ "zwwm" ];
  };

  meta = {
    description = "C++26 post-Wayland compositor";
    homepage = "https://github.com/zwwmWM/zwwm";
    license = lib.licenses.bsd3;
    maintainers = import ./maintainers.nix;
    platforms = lib.platforms.linux;
    mainProgram = "zwwm-session";
  };
}
