find_package(PkgConfig REQUIRED)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(SPA REQUIRED IMPORTED_TARGET libspa-0.2)
pkg_check_modules(LIBDRM REQUIRED IMPORTED_TARGET libdrm)
pkg_check_modules(GBM REQUIRED IMPORTED_TARGET gbm)
# sd-bus: libsystemd, or basu where there is no systemd.
pkg_search_module(SDBUS REQUIRED IMPORTED_TARGET libsystemd basu)

add_executable(xdg-desktop-portal-zwwm
  src/main.cpp
  src/access_portal.cpp
  src/access_portal.hpp
  src/bus.cpp
  src/bus.hpp
  src/capture_client.cpp
  src/capture_client.hpp
  src/captures.cpp
  src/captures.hpp
  src/dialogs.cpp
  src/dialogs.hpp
  src/file_chooser_portal.cpp
  src/file_chooser_portal.hpp
  src/loop.cpp
  src/loop.hpp
  src/screenshot_portal.cpp
  src/screenshot_portal.hpp
  src/screencast_portal.cpp
  src/screencast_portal.hpp
  src/settings_portal.cpp
  src/settings_portal.hpp
  src/pipewire_stream.cpp
  src/pipewire_stream.hpp
)
include("${CMAKE_CURRENT_SOURCE_DIR}/../packaging/freebsd/FreeBSDPatches.cmake")
zwwm_freebsd_patch(xdg-desktop-portal-zwwm)
if(SDBUS_MODULE_NAME STREQUAL "basu")
  target_compile_definitions(xdg-desktop-portal-zwwm PRIVATE ZWWM_SD_BUS_BASU)
endif()
target_link_libraries(xdg-desktop-portal-zwwm PRIVATE
  PkgConfig::PIPEWIRE
  PkgConfig::SPA
  PkgConfig::LIBDRM
  PkgConfig::GBM
  PkgConfig::SDBUS
  zwayland-client
  zwwm::protocol_metadata
  zwwm-ui
)
target_compile_options(xdg-desktop-portal-zwwm PRIVATE ${ZWWM_VW_WARNINGS})

include(GNUInstallDirs)
install(TARGETS xdg-desktop-portal-zwwm RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES data/zwwm.portal DESTINATION "${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals")
install(FILES data/zwwm-gtk.portal DESTINATION "${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals")
install(FILES data/zwwm-portals.conf DESTINATION "${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal")
install(FILES data/org.freedesktop.impl.portal.desktop.zwwm.service
        DESTINATION "${CMAKE_INSTALL_DATADIR}/dbus-1/services")
