cmake_minimum_required(VERSION 3.22)

# Board-owned top-level build. CubeMX writes this file only once and does not
# overwrite it. The generated sources come from cmake/stm32cubemx/, which
# CubeMX does regenerate, so peripherals added in the .ioc are built without
# editing anything here.
#
# Artifacts (build dir):
#   Thermocouple-PrototypeBootloader.elf/.bin        bootloader, 0x08000000
#   Thermocouple-Prototype.elf, -slotB.elf           application, one link per slot
#   Thermocouple-Prototype.slot{A,B}.launchcore.img  images with header
#   Thermocouple-Prototype.factory.bin               bootloader + slot A + metadata
#   Thermocouple-Prototype.seds                      update package (both slots, bootloader)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()
set(CMAKE_PROJECT_NAME Thermocouple-Prototype)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
project(${CMAKE_PROJECT_NAME})
enable_language(C ASM)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
include(cmake/own_linker_script.cmake)

# ------------------------------------------------------------------ options
option(ENABLE_BOARD_WATCHDOG "Start the independent watchdog (4 s)" ON)
set(LAUNCHCORE_APP_VERSION "1.0.0" CACHE STRING "Application version (M.m.p)")
set(TC_BOOTLOADER_VERSION "3" CACHE STRING "Bootloader version; a board installs only a higher one than it has")
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_signing_default OFF)
else()
    set(_signing_default ON)
endif()
option(TC_SIGNING "Signing bootloader and Ed25519-signed images (OFF: no-sign bench bootloader)" ${_signing_default})
set(TC_SIGNING_KEY_FILE "" CACHE FILEPATH "Encrypted key file (.lckey) that signs (default: LaunchCore's team key)")
set(TC_SIGNING_PUBLIC_KEYS "" CACHE STRING "Public keys the bootloader trusts (default: LaunchCore's seds-signing.pub)")
set(TC_TEST_CRASH_AFTER_MS "0" CACHE STRING "Rollback test image: crash this many ms after boot (0 = off)")
if(NOT LAUNCHCORE_APP_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
    message(FATAL_ERROR "LAUNCHCORE_APP_VERSION must look like 1.2.3")
endif()
if(CMAKE_MATCH_1 GREATER 255 OR CMAKE_MATCH_2 GREATER 255 OR CMAKE_MATCH_3 GREATER 255)
    message(FATAL_ERROR "LAUNCHCORE_APP_VERSION: each part is at most 255")
endif()
# Packed like launchcore_image_packed_version().
math(EXPR TC_APP_VERSION "(${CMAKE_MATCH_1} << 24) | (${CMAKE_MATCH_2} << 16) | (${CMAKE_MATCH_3} << 8)")
if(NOT TC_TEST_CRASH_AFTER_MS MATCHES "^[0-9]+$")
    message(FATAL_ERROR "TC_TEST_CRASH_AFTER_MS must be a number")
endif()
if(TC_TEST_CRASH_AFTER_MS GREATER 0)
    message(WARNING "This application crashes itself after ${TC_TEST_CRASH_AFTER_MS} ms (rollback test image)")
endif()

# ------------------------------------------------------------------ targets
# CubeMX adds its sources to ${CMAKE_PROJECT_NAME}. They move into one object
# library, linked twice: the application runs in place from either slot.
add_executable(${CMAKE_PROJECT_NAME})
add_subdirectory(cmake/stm32cubemx)
include(cmake/board_layout.cmake)
set(TC_APP_SLOT_B ${CMAKE_PROJECT_NAME}-slotB)
get_target_property(_mx_sources ${CMAKE_PROJECT_NAME} SOURCES)
get_target_property(_mx_libs ${CMAKE_PROJECT_NAME} LINK_LIBRARIES)
set_property(TARGET ${CMAKE_PROJECT_NAME} PROPERTY SOURCES "")

file(GLOB _own_sources CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/App/Src/*.c" "${CMAKE_SOURCE_DIR}/Common/Src/*.c")
add_library(tc_app OBJECT ${_mx_sources} ${_own_sources})
set_source_files_properties(${_own_sources} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
target_link_libraries(tc_app PUBLIC stm32cubemx)
target_include_directories(tc_app PRIVATE App/Inc Common/Inc Bootloader)
target_compile_definitions(tc_app PRIVATE
    TC_APP_VERSION=${TC_APP_VERSION}u
    TC_APP_VERSION_STRING="${LAUNCHCORE_APP_VERSION}"
    TC_TEST_CRASH_AFTER_MS=${TC_TEST_CRASH_AFTER_MS}
    BOARD_WATCHDOG_ENABLE=$<BOOL:${ENABLE_BOARD_WATCHDOG}>)
add_executable(${TC_APP_SLOT_B})
foreach(_t IN ITEMS ${CMAKE_PROJECT_NAME} ${TC_APP_SLOT_B})
    target_link_libraries(${_t} tc_app ${_mx_libs} m)
endforeach()

include(cmake/launchcore_tc.cmake)
