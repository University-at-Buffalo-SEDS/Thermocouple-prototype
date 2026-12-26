# Hardware tests

A small separate firmware (`HwTest/`) that tests the board itself before the
main firmware goes on. It is built on SEDS SparkCore (pinned in
`cmake/sparkcore_fetch.cmake`), the test framework every SEDS board shares: its
runner, result lines, sweeps, benchmarks, host tool and the options of
`./build.py hwtest` itself. The board keeps only its tests
(`HwTest/Src/test_*.c`), their list in `HwTest/board.json` and the port in
`HwTest/Src/port.c` and `bench_port.c`; `tools/hwtest.py` only finds SparkCore
(`--sparkcore DIR`, `$SPARKCORE_DIR`, or the pinned commit, fetched into
`.deps/` on first use). It has no bootloader, and it needs only the ST-Link on
J5: the report comes over SWD. It uses the same CubeMX set-up code as the
application, so an `.ioc` edit applies to both.

```sh
./build.py hwtest -h                     # lists every test
./build.py hwtest --all --run            # everything that needs no extra connection
./build.py hwtest --adc --input --run    # any combination
./build.py hwtest --usb --run            # with a USB data cable to a computer
./build.py hwtest --all --all-bench --run   # then the benchmarks, if every test passed
./build.py hwtest --all --run --sparkcore ../SEDSSparkCore   # another SparkCore checkout
```

Without `--run` it only builds `build/HwTest/TC-HwTest.bin`. With `--run` it
flashes that over the ST-Link and starts SparkCore's host tool, which needs
OpenOCD (`brew install open-ocd`); it resets the board through the probe.

## Before you start

- Connect the ST-Link to J5: pin 1 SWDIO, pin 2 SWCLK. **J5 has no GND and no
  3V3 pin**: take GND from another connector. An ST-Link that wants a target
  voltage (VTref) needs the board's 3V3 too.
- Power the board from the battery connector *or* from USB, never from both
  ([hardware-notes.md](hardware-notes.md#4-vbus-and-vbat-are-one-net)).
- `--run` **replaces the first stage** and the start of slot A (the image may
  use up to 128 KiB). Bootloader copy A, the boot records and the settings
  stay. Afterwards: a full `./build.py flash`, not `--stage app` or
  `--stage bootloader`.

## The live view

`--run` opens SparkCore's live view in the terminal: the tests on the left
(done, running, coming, then the benchmarks), every step of the chosen test on
the right, and below it what the board sent. Tab moves between the panes, ↑ ↓
choose a test or scroll, `f` follows the running test, `o` shows the board's
output full height, `r` runs again, `q` quits. SparkCore's
`docs/host-tools.md` has every key.

Each run is saved in `build/HwTest/runs/` as text and as JSON, with the
firmware version and every measured value. SparkCore reopens and compares them:

```sh
python3 .deps/sparkcore-<commit>/tools/sparkcore.py view build/HwTest/runs/<run>.json
python3 .deps/sparkcore-<commit>/tools/sparkcore.py compare <old>.json <new>.json
python3 .deps/sparkcore-<commit>/tools/sparkcore.py sim --board HwTest --hang adc   # no board needed
```

`--no-tui` prints plain text instead, as does a run without a terminal (a
script or CI).

## Reading the result

```
[input] sensor terminals: bias, filter resistors, ADC pins
  ..    measuring the bias of both terminals
  --    terminals open
  ok    IN_P bias, R1 and R2: 2.190 V (1.95 to 2.45)
  FAIL  ADC pins 7 and 8 both reach TS_N (2310 mV, limit 100)
[input] FAIL (640 ms)
HWTEST RESULT: FAIL (3 passed, 1 failed, 0 skipped)
```

(An example of the format, not a measurement; `..` says what comes next, `warn`
a fault the board works without: shown, but the test still passes.) `build.py` exits with 0 (pass),
1 (fail or no answer), 2 (could not build, flash or connect) or 3 (incomplete).
A test that hangs is ended by the watchdog after 4 s, and one that crashes the
CPU by the board's fault handler; either is reported as
`FAIL (hung, watchdog reset)`, with the fault address after a crash, and the remaining tests still run. A test that sweeps a
bus says how far it passed (`adc PASS, passed up to 6.0 MHz`).

The report repeats its last line every 10 s. `tc-ui` shows it as well:
`./build.py ui -- hwtest` follows it, `--rerun` starts it again, and the
Console tab has a button for that.

## The tests

The limits are calculated from the schematic and the data sheets. They have not
been checked against a real board yet: if a good board misses one, correct the
limit in `HwTest/Src`.

### `mcu`
Device ID, flash size, crystal Y2 (8 MHz), 48 MHz clock, option bytes (dual
bank, not swapped, no readout protection), all RAM, the SHA-256 unit the
bootloader relies on, 3V3 and die temperature.

### `lse`
The 32.768 kHz oscillator Y1 runs, and agrees with Y2 within 250 ppm.

### `adc`
The ADS122S14 answers with its ID; at every SPI1 clock from 187.5 kHz to
6 MHz (the application's, and the fastest step under the part's 10 MHz), 512
register writes are read back with CRC; offset and noise with internally
shorted inputs; die temperature. The application's 6 MHz is put back after the
sweep. Garbage or a
constant 0xFF points at SCLK, MISO, MOSI or CS (PA5, PA6, PA7, PB0).

### `supply`
3V3A at the ADC (U2) and 3V3 at the MCU (U3), 3.2 to 3.4 V.

### `input`
Bias resistors R1, R2 and R5, then each ADC input pin and RN1, using the ADC's
own current sources. Works with the terminals open or with a sensor connected.
Afterwards the terminal voltage is printed once a second: touch or heat the
thermocouple and watch it move.

### `cj`
R6 is connected to both ADC pins, and whether it has a return path to GND. On
an unmodified board it has none, which is reported but is not a failure
([hardware-notes.md](hardware-notes.md#2-cold-junction-rtd-r6-has-no-return-path)).

### `can`
200 pulses of 2 µs through the CAN transceiver and back. TXD and RXD are
crossed on this board, so this proves U1 works, not that CAN is usable; the
test passes with a warning saying so.

### `gpio`
The two J7 pins: shorts to GND, to 3V3 and to each other. Unplug J7 first.

### `usb`
A computer must enumerate the board within 10 s. The report says how far it
got, which tells a missing cable from a bad D+ or D− joint.

## Benchmarks

`--bench cpu memory` or `--all-bench` adds SparkCore's benchmarks; they run only
after every test passed. This board has:

| benchmark | what it measures here |
|---|---|
| `cpu` | SparkMark, per second and per MHz |
| `memory` | SRAM1/2, SRAM4 and flash, with and without the ICACHE |
| `crypto` | SHA-256 in the HASH unit and CRC-32 in the CRC unit against software; AES-128 in software (no unit) |
| `math` | float FIR, biquad, FFT; Q15 dot product |
| `irq` | interrupt latency on FMAC's unused interrupt line |
| `dma` | GPDMA1 memory-to-memory copy of 4 KiB against `memcpy` |
| `adc` | ADC1 converting VREFINT back to back into a buffer by GPDMA (about 19 kS/s at the 814.5-cycle sampling time VREFINT needs), then block statistics. The reference is the VREF+ pin; the chip's internal reference buffer is never used. ADC1 is set back to single conversions afterwards. |
| `frame` | the link framing of USB and SWD (header, payload, CRC-32): encode and decode of a 64-byte payload |
| `storage` | not applicable: the board has no SD card (SparkCore's storage benchmark needs one) |

The hooks are in `HwTest/Src/bench_port.c`.
