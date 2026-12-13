find_package(PkgConfig REQUIRED)
include(GNUInstallDirs)
find_package(glslang CONFIG REQUIRED)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)

add_library(zwwm_renderer STATIC
  src/color.cpp
  src/aces.cpp
  src/scene.cpp
  src/shader_compiler.cpp
  src/vulkan.cpp
)

target_include_directories(zwwm_renderer PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(zwwm_renderer
  PUBLIC zwwm::vlk
  PRIVATE PkgConfig::PNG glslang::glslang glslang::SPIRV glslang::glslang-default-resource-limits)
target_compile_definitions(zwwm_renderer PRIVATE
  ZWWM_DATA_DIR="${CMAKE_INSTALL_FULL_DATADIR}/zwwm"
  ZWWM_SOURCE_DATA_DIR="${CMAKE_SOURCE_DIR}/zwwm/data"
)
target_compile_options(zwwm_renderer PRIVATE -Wall -Wextra -Wpedantic -Werror -Wno-missing-designated-field-initializers)
add_library(zwwm::renderer ALIAS zwwm_renderer)
