add_executable(zwwm-notify main.cpp)
target_link_libraries(zwwm-notify PRIVATE zwwm-ui)
target_compile_options(zwwm-notify PRIVATE ${ZWWM_VW_WARNINGS})

include(GNUInstallDirs)
install(TARGETS zwwm-notify RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
