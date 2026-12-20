# LaunchCore integration: bootloader, update library in the application,
# images, factory image and update package.
include("${CMAKE_SOURCE_DIR}/cmake/launchcore_fetch.cmake")  # sets LC
include("${CMAKE_SOURCE_DIR}/cmake/launchcore_strict_api.cmake")
launchcore_require_strict_api("${LC}")
include("${LC}/cmake/launchcore_crypto.cmake")
include("${LC}/cmake/launchcore_stm32.cmake")

if(TC_SIGNING_KEY_FILE STREQUAL "")
    set(_key "${LC}/keys/seds-signing.lckey")
else()
    get_filename_component(_key "${TC_SIGNING_KEY_FILE}" ABSOLUTE)
endif()
if(TC_SIGNING_PUBLIC_KEYS STREQUAL "")
    set(_pubs "${LC}/keys/seds-signing.pub")
else()
    set(_pubs ${TC_SIGNING_PUBLIC_KEYS})
endif()
if(TC_SIGNING)
    set(_signing 1)
    set(_sign_args)
    message(STATUS "Signing: images signed with ${_key}; bootloader trusts ${_pubs}")
else()
    set(_signing 0)
    set(_sign_args --no-sign)
endif()

set(_hal_inc "${CMAKE_SOURCE_DIR}/Drivers/STM32U5xx_HAL_Driver/Inc")
set(_cmsis_inc "${CMAKE_SOURCE_DIR}/Drivers/CMSIS/Device/ST/STM32U5xx/Include" "${CMAKE_SOURCE_DIR}/Drivers/CMSIS/Include")
set(_hal "${CMAKE_SOURCE_DIR}/Drivers/STM32U5xx_HAL_Driver/Src")
launchcore_select_crc32_backend(OUT _crc_backend FAMILY STM32U5 SOURCE_VAR _crc_source
    INCLUDE_DIRS ${_cmsis_inc} DEFINITIONS STM32U535xx)
set(_lc_includes "${LC}/bootloader/include" "${LC}/update_lib/include" "${CMAKE_SOURCE_DIR}/Bootloader")
# The bootloader and the application must agree on these.
set(_lc_definitions
    "LAUNCHCORE_CONFIG_FILE=\"board_launchcore_config.h\""
    LAUNCHCORE_BOOTLOADER_VERSION=${TC_BOOTLOADER_VERSION}u
    LAUNCHCORE_SIGNING=${_signing})

# ---------------------------------------------------------------- application
target_sources(tc_app PRIVATE
    "${_crc_source}"
    "${LAUNCHCORE_SHA256_STM32_HAL_SOURCE}"
    "${LC}/bootloader/src/signing_policy.c"
    "${LC}/bootloader/src/metadata.c"
    "${LC}/bootloader/src/persist.c"
    "${LC}/bootloader/src/image_validate.c"
    "${LC}/bootloader/src/bundle.c"
    "${LC}/bootloader/src/bootloader_copies.c"
    "${LC}/bootloader/src/storage.c"
    "${LC}/update_lib/src/update_begin.c"
    "${LC}/update_lib/src/update_write.c"
    "${LC}/update_lib/src/update_finish.c"
    "${LC}/update_lib/src/update_abort.c"
    "${LC}/update_lib/src/bundle_update.c"
    "${LC}/update_lib/src/confirm_boot.c"
    "${LC}/update_lib/src/update_status.c"
    "${LC}/update_lib/src/boot_info_read.c"
    "${CMAKE_SOURCE_DIR}/Bootloader/storage_internal_flash.c")
target_include_directories(tc_app PRIVATE ${_lc_includes})
target_compile_definitions(tc_app PRIVATE ${_lc_definitions})

launchcore_generate_slot_linker_scripts(
    BSP_CONFIG "${CMAKE_SOURCE_DIR}/Bootloader/board_config.h"
    LAYOUT_PREFIX BOARD
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/linker"
    SLOTS A B
    CPU cortex-m33
    HEADER_SIZE ${BOARD_IMAGE_HEADER_BYTES}
    VECTOR_ALIGNMENT 0x400
    REGIONS "RAM:rwx:${BOARD_RAM_FREE}:0x3D000"
    DATA_REGION RAM STACK_REGION RAM
    HEAP_SIZE 0x400 STACK_SIZE 0x2000
    OUT_APPLICATION_SCRIPTS _app_linker)
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE -T "${_app_linker_A}" "-Wl,-Map=${CMAKE_PROJECT_NAME}.map")
target_link_options(${TC_APP_SLOT_B} PRIVATE -T "${_app_linker_B}" "-Wl,-Map=${TC_APP_SLOT_B}.map")

# ---------------------------------------------------------------- bootloader
set(_boot ${CMAKE_PROJECT_NAME}Bootloader)
set(_core app_install boot_info boot_select bootloader_copies bootloader_update bundle delta image_validate metadata persist
    recovery recovery_install signing_auth signing_policy storage thermal thermal_boot main boot_jump)
list(TRANSFORM _core PREPEND "${LC}/bootloader/src/")
list(TRANSFORM _core APPEND ".c")
add_executable(${_boot} ${_core} "${_crc_source}" "${LAUNCHCORE_SHA256_STM32_HAL_SOURCE}"
    "${LC}/bootloader/drivers/cortex_m/dwt_tick.c"
    "${CMAKE_SOURCE_DIR}/Bootloader/platform.c"
    "${CMAKE_SOURCE_DIR}/Bootloader/thermal_board.c"
    "${CMAKE_SOURCE_DIR}/Common/Src/thermal_u5.c"
    "${CMAKE_SOURCE_DIR}/Bootloader/storage_internal_flash.c"
    "${CMAKE_SOURCE_DIR}/Core/Src/system_stm32u5xx.c"
    "${CMAKE_SOURCE_DIR}/startup_stm32u535xx.s"
    "${_hal}/stm32u5xx_hal_flash.c" "${_hal}/stm32u5xx_hal_flash_ex.c" "${_hal}/stm32u5xx_hal_icache.c"
    "${_hal}/stm32u5xx_hal_hash.c" "${_hal}/stm32u5xx_hal_hash_ex.c" "${_hal}/stm32u5xx_hal_cortex.c"
    "${_hal}/stm32u5xx_hal_dma.c")
if(TC_SIGNING)
    launchcore_enable_signing(TARGET ${_boot} KEYS ${_pubs})
else()
    launchcore_report_no_sign("${_boot}")
endif()
target_include_directories(${_boot} PRIVATE ${_lc_includes} "${CMAKE_SOURCE_DIR}/Common/Inc" "${CMAKE_SOURCE_DIR}/Core/Inc" "${_hal_inc}" ${_cmsis_inc})
target_compile_definitions(${_boot} PRIVATE ${_lc_definitions} USE_HAL_DRIVER STM32U535xx TC_IN_BOOTLOADER=1)
target_compile_options(${_boot} PRIVATE $<$<COMPILE_LANGUAGE:C>:-Os>)
# Runs from RAM, loaded there by the first stage from either copy.
target_link_options(${_boot} PRIVATE -T "${CMAKE_SOURCE_DIR}/Bootloader/linker_bootloader_ram.ld"
    "-Wl,-Map=${_boot}.map" -Wl,--undefined=launchcore_signing_marker)
set_property(TARGET ${_boot} APPEND PROPERTY LINK_DEPENDS "${CMAKE_SOURCE_DIR}/Bootloader/linker_bootloader_ram.ld")
target_link_libraries(${_boot} m)

# The first stage in page 0: written once over SWD and never updated, so
# nothing here may change once boards carry it (board_config.h and
# board_launchcore_config.h have the same numbers). Its stack ends where the
# bootloader's RAM image begins.
set(_first_stage ${CMAKE_PROJECT_NAME}FirstStage)
launchcore_add_first_stage(${_first_stage} CHIP STM32U5
    COPY_A ${BOARD_BOOTLOADER_COPY_A_BASE} COPY_B ${BOARD_BOOTLOADER_COPY_B_BASE}
    COPY_SIZE ${BOARD_BOOTLOADER_COPY_SIZE}
    RAM_BASE ${BOARD_RAM_BOOTLOADER} HANDOFF ${BOARD_RAM_HANDOFF} STACK ${BOARD_RAM_BOOTLOADER})

# ---------------------------------------------------------------- artifacts
set(_out "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}")
add_custom_command(TARGET ${_boot} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${_boot}> "${_boot}.bin" VERBATIM)
function(tc_make_image target slot base vector)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${target}> "${_out}.slot${slot}.bin"
        COMMAND "${Python3_EXECUTABLE}" "${LC}/tools/mkimage.py"
                --input "${_out}.slot${slot}.bin" --output "${_out}.slot${slot}.launchcore.img"
                --slot-base "${base}" --vector-table "${vector}" --header-size "${BOARD_IMAGE_HEADER_BYTES}"
                --elf $<TARGET_FILE:${target}> --check-vectors error
                --version "${LAUNCHCORE_APP_VERSION}" --xip ${_sign_args}
        VERBATIM)
endfunction()
tc_make_image(${CMAKE_PROJECT_NAME} A ${BOARD_SLOT_A_BASE} ${BOARD_VECTOR_TABLE})
tc_make_image(${TC_APP_SLOT_B} B ${BOARD_SLOT_B_BASE} ${BOARD_SLOT_B_VECTOR_TABLE})

# The bootloader as an update; unsigned until sign_release.py signs it below.
set(_bundle "${_out}.bootloader.lcbundle")
add_custom_command(OUTPUT "${_bundle}"
    COMMAND "${Python3_EXECUTABLE}" "${LC}/tools/mkbundle.py" --no-sign
            --bootloader "${_boot}.bin" --bootloader-version "${TC_BOOTLOADER_VERSION}" --output "${_bundle}"
    DEPENDS ${_boot} "${LC}/tools/mkbundle.py" VERBATIM)

set(_images ${CMAKE_PROJECT_NAME} ${TC_APP_SLOT_B} "${_bundle}")
if(TC_SIGNING)
    set(_pub_args)
    foreach(_p IN LISTS _pubs)
        list(APPEND _pub_args --pub "${_p}")
    endforeach()
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/signed.stamp"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/sign_release.py"
                --launchcore "${LC}" --key-file "${_key}" ${_pub_args}
                --image "${_out}.slotA.launchcore.img" --image "${_out}.slotB.launchcore.img"
                --bundle "${_bundle}"
                --stamp "${CMAKE_BINARY_DIR}/signed.stamp"
        DEPENDS ${_images} "${CMAKE_SOURCE_DIR}/tools/sign_release.py" "${_key}"
        COMMENT "Signing both images and the bootloader update (Ed25519)" USES_TERMINAL VERBATIM)
    list(APPEND _images "${CMAKE_BINARY_DIR}/signed.stamp")
endif()
# For SWD: the first stage and the bootloader (signed, in signing builds) in
# both copies, marked CONFIRMED. mkbootfactory.py refuses a bootloader too big
# for a copy.
set(_first_stage_bin "$<TARGET_FILE_DIR:${_first_stage}>/${_first_stage}.bin")
add_custom_command(OUTPUT "${_out}.bootloader.hex"
    COMMAND "${Python3_EXECUTABLE}" "${LC}/tools/mkbootfactory.py"
            --first-stage "${_first_stage_bin}" --first-stage-base "${LAUNCHCORE_INTERNAL_FLASH_BASE}"
            --bundle "${_bundle}"
            --copy ${BOARD_BOOTLOADER_COPY_A_BASE} --copy ${BOARD_BOOTLOADER_COPY_B_BASE}
            --copy-size ${BOARD_BOOTLOADER_COPY_SIZE} --output "${_out}.bootloader.hex"
    DEPENDS ${_first_stage} ${_images} "${LC}/tools/mkbootfactory.py" VERBATIM)
# Everything for SWD in one flat file: first stage, slot A, both copies and
# both metadata pages (so a factory flash leaves no older boot record).
add_custom_command(OUTPUT "${_out}.factory.bin"
    COMMAND "${Python3_EXECUTABLE}" "${LC}/tools/mkfactory.py"
            --bootloader "${_first_stage_bin}" --bootloader-base "${LAUNCHCORE_INTERNAL_FLASH_BASE}"
            --app "${_out}.slotA.launchcore.img" --app-base "${BOARD_SLOT_A_BASE}"
            --metadata-base "${BOARD_METADATA0_BASE}" --metadata1-base "${BOARD_METADATA1_BASE}"
            --metadata-size "${LAUNCHCORE_FLASH_ERASE_SIZE}" --output "${_out}.factory.bin"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/overlay_hex.py"
            --image "${_out}.factory.bin" --base "${LAUNCHCORE_INTERNAL_FLASH_BASE}" --hex "${_out}.bootloader.hex"
    DEPENDS ${_first_stage} ${_images} "${_out}.bootloader.hex" "${CMAKE_SOURCE_DIR}/tools/overlay_hex.py" VERBATIM)
add_custom_command(OUTPUT "${_out}.seds"
    COMMAND "${Python3_EXECUTABLE}" "${LC}/tools/seds_package.py" make --board "${CMAKE_PROJECT_NAME}"
            --image "A=${_out}.slotA.launchcore.img" --image "B=${_out}.slotB.launchcore.img"
            --bootloader-bundle "${_bundle}" --output "${_out}.seds"
    DEPENDS ${_images} "${LC}/tools/seds_package.py" VERBATIM)
add_custom_target(tc-package ALL DEPENDS "${_out}.factory.bin" "${_out}.bootloader.hex" "${_out}.seds")
