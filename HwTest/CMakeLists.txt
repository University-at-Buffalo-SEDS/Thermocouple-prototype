cmake_minimum_required(VERSION 3.22)

# Hardware test firmware on SEDS SparkCore (docs/hardware-tests.md): a separate
# project without the bootloader. ./build.py hwtest configures it in
# build/HwTest. By hand:
#   cmake -S HwTest -B build/HwTest -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/gcc-arm-none-eabi.cmake "-DTC_HWTEST=mcu;adc" "-DTC_BENCH=cpu"
# The tests, their descriptions and the SPI1 sweep limit are in board.json.

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_PROJECT_NAME TC-HwTest)
project(${CMAKE_PROJECT_NAME} C ASM)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
include("${ROOT}/cmake/own_linker_script.cmake")
include("${ROOT}/cmake/sparkcore_fetch.cmake")

set(TC_HWTEST "" CACHE STRING "Tests to build in (board.json)")
set(TC_BENCH "" CACHE STRING "Benchmarks to build in (board.json); they run only when every test passed")
if(NOT TC_HWTEST)
    message(FATAL_ERROR "Set TC_HWTEST to one or more tests of HwTest/board.json")
endif()
add_executable(${CMAKE_PROJECT_NAME})
sparkcore_add_hwtest(${CMAKE_PROJECT_NAME}
    MANIFEST "${CMAKE_CURRENT_LIST_DIR}/board.json"
    TESTS ${TC_HWTEST}
    BENCHMARKS ${TC_BENCH})

# CubeMX's own list of sources, so peripherals added in the .ioc are included.
add_subdirectory("${ROOT}/cmake/stm32cubemx" cubemx)
set(_own Src/port.c Src/bench_port.c Src/test_mcu.c Src/test_analog.c Src/test_io.c
    "${ROOT}/Common/Src/board.c" "${ROOT}/Common/Src/ads122s14.c" "${ROOT}/Common/Src/usb_cdc.c"
    "${ROOT}/Common/Src/link_framing.c")
target_sources(${CMAKE_PROJECT_NAME} PRIVATE ${_own})
set_source_files_properties(${_own} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE Inc "${ROOT}/Common/Inc" "${ROOT}/Bootloader")
# The HAL waits 5 s for the LSE, longer than the 4 s watchdog: a dead Y1 would
# look like a hang. The HAL's RCC driver is in CubeMX's STM32_Drivers library.
foreach(_t ${CMAKE_PROJECT_NAME} STM32_Drivers)
    target_compile_definitions(${_t} PRIVATE LSE_STARTUP_TIMEOUT=2000UL)
endforeach()
target_link_libraries(${CMAKE_PROJECT_NAME} STM32_Drivers stm32cubemx m)
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE -T "${CMAKE_CURRENT_LIST_DIR}/hwtest.ld")
set_property(TARGET ${CMAKE_PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/hwtest.ld")
add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${CMAKE_PROJECT_NAME}> "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin"
    VERBATIM)
# For ./build.py hwtest: where SparkCore's host tool is.
file(WRITE "${CMAKE_BINARY_DIR}/sparkcore_dir.txt" "${SPARKCORE_DIR}\n")
