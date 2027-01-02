cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(zwwm-renderer LANGUAGES CXX)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "zwwm-renderer requires Clang")
  endif()
  set(CMAKE_CXX_STANDARD 26)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ZWWM_VLK REQUIRED IMPORTED_TARGET zwwm-vlk)
  set(ZWWM_RENDERER_VLK PkgConfig::ZWWM_VLK)
else()
  set(ZWWM_RENDERER_VLK zwwm::vlk)
endif()

find_package(PkgConfig REQUIRED)
include(GNUInstallDirs)
find_package(glslang CONFIG REQUIRED)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)

add_library(zwwm-renderer
  src/color.cpp
  src/aces.cpp
  src/geometry.cpp
  src/shader_compiler.cpp
  src/vulkan.cpp
  src/window.cpp
)
add_library(zwwm::renderer ALIAS zwwm-renderer)

target_include_directories(zwwm-renderer PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(zwwm-renderer
  PUBLIC ${ZWWM_RENDERER_VLK}
  PRIVATE PkgConfig::PNG glslang::glslang glslang::SPIRV glslang::glslang-default-resource-limits)
target_compile_features(zwwm-renderer PUBLIC cxx_std_26)
target_compile_definitions(zwwm-renderer PRIVATE
  ZWWM_DATA_DIR="${CMAKE_INSTALL_FULL_DATADIR}/zwwm"
  ZWWM_SOURCE_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../zwwm/data"
)
target_compile_options(zwwm-renderer PRIVATE -Wall -Wextra -Wpedantic -Werror)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../.version" ZWWM_RENDERER_VERSION LIMIT_COUNT 1)
  set_target_properties(zwwm-renderer PROPERTIES VERSION "${ZWWM_RENDERER_VERSION}")
  configure_file(zwwm-renderer.pc.in zwwm-renderer.pc @ONLY)
  install(TARGETS zwwm-renderer
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/zwwm-renderer.pc" DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")
  install(FILES ../LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/zwwm-renderer")
endif()
