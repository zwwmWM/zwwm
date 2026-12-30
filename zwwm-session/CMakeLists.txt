add_executable(zwwm-session main.cpp)
target_compile_options(zwwm-session PRIVATE -Wall -Wextra -Wpedantic -Werror)

include(GNUInstallDirs)
install(TARGETS zwwm-session RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
