# Editing the board set-up in CubeMX

`Thermocouple-Prototype.ioc` is the source of the pin, clock and peripheral
set-up. Open it in STM32CubeMX 6.19 or later, change it, and press *Generate
Code*. Nothing else in the repository has to be edited by hand for that:

- The build takes its source list from `cmake/stm32cubemx/CMakeLists.txt`,
  which CubeMX rewrites. New peripherals are compiled into the application and
  the hardware test.
- Our code is in `App/`, `Common/`, `Bootloader/` and `HwTest/`, which CubeMX
  never touches, and in a few USER CODE blocks of `Core/Src/main.c`, which it
  keeps, and in the NMI handler of `Core/Src/stm32u5xx_it.c` (flash ECC errors
  for LaunchCore's two bootloader copies). If a block is ever lost: `python3 tools/apply_user_code.py`.
- CubeMX also writes `STM32U535xx_FLASH.ld` and `_RAM.ld`. They are not used:
  the linker scripts come from `Bootloader/board_config.h`.

Then run `./build.py build` and `./build.py test`.

Keep these, because the firmware or the board relies on them
(`tests/test_project.py` checks most of them):

| Setting | Why |
|---|---|
| SPI1 on PA5/PA6/PA7, mode 1, at most 10 MHz; PB0 output, high | the ADC |
| PB9 is an input | U1 drives it ([hardware-notes.md](hardware-notes.md)) |
| SWD enabled on PA13/PA14 | flashing, and the data link |
| USB_DRD_FS, its global interrupt, HSI48 with CRS from USB SOF | USB |
| System clock 48 MHz | timing of the watchdog and tests |
| HASH, CRC, ADC1 (VREFINT), ICACHE | images, supply measurement |
| *Do not generate function call* for IWDG and USB_DRD_FS | the firmware starts them itself |
| Project Manager: toolchain CMake, *Keep User Code* | the build |
