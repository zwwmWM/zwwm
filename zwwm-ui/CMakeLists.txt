add_library(zwwm-ui STATIC
  src/controls.cpp
  src/file_browser.cpp
  src/pixels.cpp
  src/selection.cpp
)
target_include_directories(zwwm-ui PUBLIC include)
target_include_directories(zwwm-ui SYSTEM PRIVATE vendor)
target_link_libraries(zwwm-ui PUBLIC vw::vw)
target_compile_options(zwwm-ui PRIVATE ${ZWWM_VW_WARNINGS})
