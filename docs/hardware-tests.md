# Hardware tests

A small separate firmware (`HwTest/`) that tests the board itself before the
main firmware goes on. It has no bootloader, and it needs only the ST-Link on
J5: the report is read out of RAM over SWD. It uses the same CubeMX set-up code
as the application, so an `.ioc` edit applies to both.

```sh
./build.py hwtest -h                     # lists every test
./build.py hwtest --all --run            # everything that needs no extra connection
./build.py hwtest --adc --input --run    # any combination
./build.py hwtest --usb --run            # with a USB data cable to a computer
```

Without `--run` it only builds `build/HwTest/TC-HwTest.bin`.

## Before you start

- Connect the ST-Link to J5: pin 1 SWDIO, pin 2 SWCLK. **J5 has no GND and no
  3V3 pin**: take GND from another connector. An ST-Link that wants a target
  voltage (VTref) needs the board's 3V3 too.
- Power the board from the battery connector *or* from USB, never from both
  ([hardware-notes.md](hardware-notes.md#4-vbus-and-vbat-are-one-net)).
- `--run` **replaces the bootloader** and the start of slot A. Settings stay.
  Afterwards: `./build.py flash`.

## Reading the result

```
[input] sensor terminals: bias, filter resistors, ADC pins
  --    terminals open
  ok    IN_P bias, R1 and R2: 2.190 V (1.95 to 2.45)
  FAIL  ADC pins 7 and 8 both reach TS_N (2310 mV, limit 100)
[input] FAIL (640 ms)
HWTEST RESULT: FAIL (3 passed, 1 failed, 0 skipped)
```

(An example of the format, not a measurement.) `build.py` exits with 0 (pass),
1 (fail), 2 (could not build, flash or connect) or 3 (incomplete). A test that
hangs is ended by the watchdog after 4 s and reported as
`FAIL (hung, watchdog reset)`; the remaining tests still run.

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
The ADS122S14 answers with its ID; 512 register writes are read back with CRC;
offset and noise with internally shorted inputs; die temperature. Garbage or a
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
crossed on this board, so this proves U1 works, not that CAN is usable.

### `gpio`
The two J7 pins: shorts to GND, to 3V3 and to each other. Unplug J7 first.

### `usb`
A computer must enumerate the board within 10 s. The report says how far it
got, which tells a missing cable from a bad D+ or D− joint.
