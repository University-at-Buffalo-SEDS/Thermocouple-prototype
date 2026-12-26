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
4. `./build.py flash` installs the first stage, both bootloader copies and the
   application. The hardware test overwrites the first stage, so flash after it.
5. `./build.py ui` shows live data. Choose the sensor under *Settings*.

## Commands

```sh
./build.py build [--release]       # bootloader, both slots, factory image, .seds package
./build.py flash [--stage app|bootloader]   # over SWD; settings are kept unless --erase-persist
./build.py hwtest --all --run      # docs/hardware-tests.md (SEDS SparkCore)
./build.py ui                      # desktop UI
./build.py ui -- -t swd monitor    # the same program as a command line
./build.py ota [--swd]             # update through the running firmware
./build.py ota --bootloader-version 4   # a newer bootloader goes along by itself
./build.py build --launchcore ../SEDSLauchCore     # try another LaunchCore than the pinned one
./build.py test                    # all tests that need no board
```

Needed: CMake, Ninja, Python 3, the Arm GNU toolchain (STM32CubeCLT's is found
by itself), STM32CubeProgrammer for flashing, and Rust for the UI. The first
build downloads LaunchCore from GitHub, and the first `hwtest` SparkCore.
The hardware test's live view needs OpenOCD.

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
0x08000000  first stage (never updated)   8 KiB
0x08008000  slot A                      192 KiB
0x08038000  bootloader copy A            32 KiB
0x08040000  slot B                      192 KiB
0x08070000  bootloader copy B            32 KiB
0x08078000  boot records, two copies     16 KiB
0x0807C000  settings                     16 KiB
```

An update goes into the free slot and starts on trial. The application confirms
itself after 5 s with a host connected, or 10 s without; if it crashes or hangs
before that, the bootloader returns to the previous one.

Firmware packages are `.seds` files, the same format for every SEDS board. When one
has a newer bootloader than the board, the UI and `./build.py ota` install that
too, with one restart; `--application` or "Firmware" leaves it out. Only a higher
version counts, so raise it with `--bootloader-version`, or in `CMakeLists.txt`
for good.

There are two bootloader copies behind a small first stage (LaunchCore 4.1,
`docs/two_bootloader_copies.md` there). A new bootloader goes into the copy that
does not run. At the restart the running one checks it, signature included, and
has the first stage start it once on trial (with a 32 s watchdog); the
application's confirmation keeps it. Any reset before that, a power loss
included, goes back to the old copy, which records the update as failed. No
update touches the first stage, and no bootloader update is accepted while the
running copy is itself unconfirmed. The bootloader runs from RAM at 0x20004000;
a copy holds up to 32,448 bytes of it (Release: about 27 KB). The first stage,
the copy addresses, the hand-off at 0x20000080 and the RAM address are frozen
once boards carry them. Keep the option bits SRAM_RST and SRAM2_RST at their
factory value and never set RCC_BDCR.LSIPREDIV: the hand-off and the trial
watchdog depend on them.

A flash word torn by a power loss (a cut metadata commit or OTA write) is a
double ECC error. The bootloader (LaunchCore 4.1, `docs/flash_ecc.md` there)
reads storage only inside its read guard: such a read comes back as zeros,
so the other metadata page or slot is used instead of a hang in the NMI.

Thermal protection (LaunchCore 3.3, `docs/thermal.md` there) watches the chip's
own temperature sensor. The STM32U535CEU6 may run its junction at up to 105 °C,
so the thresholds are 20 °C below LaunchCore's defaults: the bootloader slows
down (by pausing; it already runs on the 4 MHz reset clock) from 70 °C, at every
reading from 80 °C, and speeds up again at 65 °C. At 95 °C the application
reports it on both links and powers down, as does the bootloader; the watchdog
wakes the chip every 4 s, and the bootloader goes straight back to Standby while
it is still at 85 °C or more. The UI warns when the chip is hot, after such a
restart and at the critical temperature. No option bytes are changed.

| Folder | Contents |
|---|---|
| `Thermocouple-Prototype.ioc`, `Core/`, `Drivers/` | CubeMX project and its output ([docs/cubemx.md](docs/cubemx.md)) |
| `App/` | application: main loop, updates, settings |
| `Common/` | shared with the hardware test: ADC driver, measurement, USB, SWD link |
| `Bootloader/` | LaunchCore port and the memory map |
| `HwTest/` | hardware test firmware on SEDS SparkCore: `board.json`, the port, the tests |
| `ui/` | host program (Rust) |
| `tools/`, `cmake/`, `tests/` | build support and tests |
| `docs/protocol.md` | the host protocol |
