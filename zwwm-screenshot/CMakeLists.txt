add_executable(zwwm-screenshot
  src/clipboard.cpp
  src/clipboard.hpp
  src/main.cpp
)
target_link_libraries(zwwm-screenshot PRIVATE
  zwwm-ui
  zwayland-client
  zwwm::protocol_metadata
)
target_compile_options(zwwm-screenshot PRIVATE ${ZWWM_VW_WARNINGS})

include(GNUInstallDirs)
install(TARGETS zwwm-screenshot RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
