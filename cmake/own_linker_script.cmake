# CubeMX's toolchain file links everything with its own STM32U535xx_FLASH.ld,
# for a single image at 0x08000000. Our targets bring their own scripts. Taken
# out here because CubeMX may write the toolchain file again.
string(REGEX REPLACE "-T *\"[^\"]*STM32U535xx_[A-Z]+\\.ld\"" "" CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS}")
