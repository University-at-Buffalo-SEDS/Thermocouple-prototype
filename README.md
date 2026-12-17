# Thermocouple Prototype

**Firmware design** · [SDD (PDF)](docs/thermocouple-prototype-SDD.pdf) · [Editable source](docs/sdd/README.md) · [Overleaf ZIP](docs/thermocouple-prototype-SDD-Overleaf.zip)

Firmware, bootloader, hardware tests and host software for the SEDS
thermocouple board: an STM32U535 with an ADS122S14 24-bit ADC. It reads
thermocouples (B E J K N R S T), platinum RTDs and NTC thermistors, and reports
over USB **or over the SWD pins alone**, so a board with a broken USB connector
is still fully usable with an ST-Link.

> **Status: not yet run on a real board.** It builds, and the host tests pass
> against a simulated ADC and board. USB, SWD and every analog value still need
> to be verified on hardware.

> **Read [docs/hardware-notes.md](docs/hardware-notes.md) before powering a
> board**: CAN and the cold-junction RTD do not work as drawn, and battery and
> USB must never be connected together.

## A new board, step by step

1. ST-Link on J5 (1 SWDIO, 2 SWCLK) and a GND wire from elsewhere; power the
   board from one source only.
2. `./build.py hwtest --all --run` tests the hardware. Continue when it passes.
3. `./build.py hwtest --usb --run` with a USB cable, if USB is wanted.
4. `./build.py flash` installs the bootloader and the application.
5. `./build.py ui` shows live data. Choose the sensor under *Settings*.

## Commands

```sh
./build.py build [--release]       # bootloader, both slots, factory image, .tcfw package
./build.py flash [--stage app]     # over SWD; settings are kept unless --erase-persist
./build.py hwtest --all --run      # docs/hardware-tests.md
./build.py ui                      # desktop UI
./build.py ui -- -t swd monitor    # the same program as a command line
./build.py ota [--swd]             # update through the running firmware
./build.py test                    # all tests that need no board
```

Needed: CMake, Ninja, Python 3, the Arm GNU toolchain (STM32CubeCLT's is found
by itself), STM32CubeProgrammer for flashing, and Rust for the UI. The first
build downloads LaunchCore from GitHub.

Debug builds are unsigned and their bootloader runs anything: for the bench.
Release builds are signed with the SEDS team key and ask for its passphrase.

## The host program (`tc-ui`)

`-t auto` (default) takes USB when the board is there, otherwise the ST-Link.
`-t usb`, `-t swd` and `-t sim` (a simulated board, for trying the UI) choose.

```sh
tc-ui status                       # firmware, supply, ADC
tc-ui monitor --csv run1.csv       # readings
tc-ui config set sensor=rtd rtd_r0=100
tc-ui log --follow
tc-ui info                         # reads the chip itself over SWD, even with no working firmware
```

The window follows the SEDS ground station and FlightForge: colours and sizes are
in `ui/src/theme.rs`, taken from their design tokens.

`info` reports chip ID, option bytes, where the CPU is executing, what is in
both slots, the last crash and the last log text.

**Calibration.** Thermocouple: short the terminals and run `tc-ui zero-tc`. RTD
and thermistor: connect a known resistor and run `tc-ui trim-current <ohm>`.

## Layout

```
0x08000000  bootloader (LaunchCore)      32 KiB
0x08008000  slot A                      224 KiB
0x08040000  slot B                      224 KiB
0x08078000  boot records, two copies     16 KiB
0x0807C000  settings                     16 KiB
```

An update goes into the free slot and starts on trial. The application confirms
itself after 5 s with a host connected, or 10 s without; if it crashes or hangs
before that, the bootloader returns to the previous one.

| Folder | Contents |
|---|---|
| `Thermocouple-Prototype.ioc`, `Core/`, `Drivers/` | CubeMX project and its output ([docs/cubemx.md](docs/cubemx.md)) |
| `App/` | application: main loop, updates, settings |
| `Common/` | shared with the hardware test: ADC driver, measurement, USB, SWD link |
| `Bootloader/` | LaunchCore port and the memory map |
| `HwTest/` | hardware test firmware |
| `ui/` | host program (Rust) |
| `tools/`, `cmake/`, `tests/` | build support and tests |
| `docs/protocol.md` | the host protocol |
