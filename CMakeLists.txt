cmake_minimum_required(VERSION 3.25)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/.version" ZWWM_VERSION LIMIT_COUNT 1)
if(NOT ZWWM_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)([-+].*)?$")
  message(FATAL_ERROR "invalid version in .version: ${ZWWM_VERSION}")
endif()
set(ZWWM_PROJECT_VERSION "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")

project(zwwm VERSION "${ZWWM_PROJECT_VERSION}" LANGUAGES C CXX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${CMAKE_CURRENT_SOURCE_DIR}/.version")

# Off the release tag, a git checkout is git-rolling-<commit>; without git, .version is used.
find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --show-prefix
                  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                  OUTPUT_VARIABLE ZWWM_GIT_PREFIX OUTPUT_STRIP_TRAILING_WHITESPACE
                  RESULT_VARIABLE ZWWM_GIT_RESULT ERROR_QUIET)
  # Only zwwm's own checkout counts, not a repository it is vendored into.
  if(ZWWM_GIT_RESULT EQUAL 0 AND ZWWM_GIT_PREFIX STREQUAL "")
    execute_process(COMMAND "${GIT_EXECUTABLE}" describe --tags --exact-match HEAD
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE ZWWM_GIT_TAG OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT ZWWM_GIT_TAG STREQUAL ZWWM_VERSION)
      execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
                      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                      OUTPUT_VARIABLE ZWWM_GIT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE)
      set(ZWWM_VERSION "git-rolling-${ZWWM_GIT_COMMIT}")
    endif()
    # Reconfigure when HEAD moves or a tag appears, so the version never goes stale.
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --absolute-git-dir
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE ZWWM_GIT_DIR OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" symbolic-ref -q HEAD
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE ZWWM_GIT_REF OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    foreach(path HEAD packed-refs refs/tags ${ZWWM_GIT_REF})
      if(EXISTS "${ZWWM_GIT_DIR}/${path}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ZWWM_GIT_DIR}/${path}")
      endif()
    endforeach()
  endif()
endif()
message(STATUS "zwwm version: ${ZWWM_VERSION}")

if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR
   NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR "zwwm requires Clang for both C and C++")
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(zwayland-scanner)
add_subdirectory(zwayland)
add_subdirectory(zwwm-protocols)
add_subdirectory(zw-lang)
add_subdirectory(zwwm-vlk)
add_subdirectory(zwwm-renderer)
# The portal, zwwm-notify and zwwm-screenshot draw their UI with vw (github:binarylinuxx/vw).
option(ZWWM_WITH_VW "Build xdg-desktop-portal-zwwm, zwwm-notify and zwwm-screenshot on vw" ON)
if(ZWWM_WITH_VW)
  find_package(vw CONFIG REQUIRED)
  # vw props are aggregates whose defaulted fields are left out on purpose.
  set(ZWWM_VW_WARNINGS -Wall -Wextra -Wpedantic -Werror -Wno-missing-designated-field-initializers)
  add_subdirectory(zwwm-ui)
  add_subdirectory(xdg-desktop-portal-zwwm)
  add_subdirectory(zwwm-notify)
  add_subdirectory(zwwm-screenshot)
endif()
add_subdirectory(zwwm)
add_subdirectory(zwwmctl)
add_subdirectory(zwwm-session)
