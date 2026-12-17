cmake_minimum_required(VERSION 3.22)

# Hardware test firmware (docs/hardware-tests.md): a separate project without
# the bootloader. ./build.py hwtest configures it in build/HwTest. By hand:
#   cmake -S HwTest -B build/HwTest -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/gcc-arm-none-eabi.cmake "-DTC_HWTEST=mcu;adc"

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

# Same names and order as tools/hwtest.py and s_tests[] in Src/main.c.
set(TC_HWTEST_NAMES mcu lse adc supply input cj can gpio usb)
set(TC_HWTEST "" CACHE STRING "Tests to build in (list of: ${TC_HWTEST_NAMES})")
if(NOT TC_HWTEST)
    message(FATAL_ERROR "Set TC_HWTEST to one or more of: ${TC_HWTEST_NAMES}")
endif()
foreach(_name IN LISTS TC_HWTEST)
    if(NOT _name IN_LIST TC_HWTEST_NAMES)
        message(FATAL_ERROR "Unknown hardware test '${_name}'. Known: ${TC_HWTEST_NAMES}")
    endif()
endforeach()
add_executable(${CMAKE_PROJECT_NAME})
foreach(_name IN LISTS TC_HWTEST_NAMES)
    string(TOUPPER "${_name}" _upper)
    if(_name IN_LIST TC_HWTEST)
        target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE HWTEST_${_upper}=1)
    else()
        target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE HWTEST_${_upper}=0)
    endif()
endforeach()

# CubeMX's own list of sources, so peripherals added in the .ioc are included.
add_subdirectory("${ROOT}/cmake/stm32cubemx" cubemx)
set(_own Src/main.c Src/hwt_pure.c Src/test_mcu.c Src/test_analog.c Src/test_io.c
    "${ROOT}/Common/Src/board.c" "${ROOT}/Common/Src/ads122s14.c" "${ROOT}/Common/Src/swd_link.c"
    "${ROOT}/Common/Src/usb_cdc.c")
target_sources(${CMAKE_PROJECT_NAME} PRIVATE ${_own})
set_source_files_properties(${_own} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE Inc "${ROOT}/Common/Inc" "${ROOT}/Bootloader")
target_link_libraries(${CMAKE_PROJECT_NAME} stm32cubemx m)
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE -T "${CMAKE_CURRENT_LIST_DIR}/hwtest.ld")
set_property(TARGET ${CMAKE_PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/hwtest.ld")
add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${CMAKE_PROJECT_NAME}> "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin"
    VERBATIM)
