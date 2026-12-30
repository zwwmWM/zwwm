find_package(Threads REQUIRED)

add_library(zwwm-ui STATIC
  src/controls.cpp
  src/file_browser.cpp
  src/file_scan.cpp
  src/file_types.cpp
  src/fuzzy.cpp
  src/pixels.cpp
  src/png.cpp
  src/selection.cpp
  src/theme.cpp
)
target_include_directories(zwwm-ui PUBLIC include)
target_link_libraries(zwwm-ui PUBLIC vw::vw Threads::Threads)
target_compile_options(zwwm-ui PRIVATE ${ZWWM_VW_WARNINGS})
include("${CMAKE_CURRENT_SOURCE_DIR}/../packaging/freebsd/FreeBSDPatches.cmake")
zwwm_freebsd_inotify(zwwm-ui)

# The selection overlay's GPU frame, compiled to vw's .vws format.
include(GNUInstallDirs)
set(ZWWM_UI_SELECTION_SHADER "${CMAKE_CURRENT_BINARY_DIR}/shaders/selection.vws")
vw_compile_shader(OUTPUT "${ZWWM_UI_SELECTION_SHADER}"
                  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/selection.comp")
add_custom_target(zwwm-ui-shaders ALL DEPENDS "${ZWWM_UI_SELECTION_SHADER}")
add_dependencies(zwwm-ui zwwm-ui-shaders)
target_compile_definitions(zwwm-ui PRIVATE
  ZWWM_UI_SHADER_DIRS="${CMAKE_INSTALL_FULL_DATADIR}/zwwm-ui:${CMAKE_CURRENT_BINARY_DIR}/shaders")
install(FILES "${ZWWM_UI_SELECTION_SHADER}" DESTINATION "${CMAKE_INSTALL_DATADIR}/zwwm-ui")
