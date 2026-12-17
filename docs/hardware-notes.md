# Hardware notes

What the schematic means for the firmware. These findings come from reading the
schematic and data sheets, **not from measurements**: confirm them on a board.

## Problems on this revision

### 1. CAN TXD and RXD are crossed

U1 pin 1 (TXD, an input) goes to PB8, and pin 4 (RXD, an output) to PB9.
FDCAN1 needs the opposite and cannot swap them, so **CAN does not work**. If
PB9 were configured as FDCAN1_TX, the MCU and U1 would drive against each
other. The `.ioc` keeps both pins as inputs with pull-ups; leave PB9 an input.
Next revision: swap the two nets.

### 2. Cold-junction RTD R6 has no return path

The far end of R6 (ColdJunction_N) goes only to ADC input AIN0, which cannot
sink the excitation current, so R6 cannot be measured. The firmware uses the
temperature sensor inside the ADC as the cold junction instead. That sensor
sits at the ADC, not at the terminals, so a temperature difference between
them becomes an error of about the same size.

Rework: wire the ColdJunction_N side of R6 to GND, then set `cj_source` to
`board-rtd`. The `cj` hardware test shows whether the rework is good. If R6
cannot be read, the firmware returns to the ADC's sensor and raises a fault.

### 3. An RTD at the terminals has no dedicated return either

The firmware works around this: current flows out of AIN5, through the sensor,
and back into AIN7, which is switched to ground as a GPIO. AIN3 and AIN2 sense
the voltage separately, so RN1 does not add to the result. Two-wire sensors
only: the resistance of the cable is part of the reading.

### 4. VBUS and VBAT are one net

USB VBUS is tied directly to +VBAT. **Never connect a battery and USB at the
same time**: the battery would feed into the computer's port. Next revision:
a diode or load switch.

### 5. The bias resistors load the sensor

R1 (1 MΩ to 3V3) and R2, R5 (2 MΩ to GND) make a broken thermocouple visible,
but they also push current through the sensor. Uncorrected, that shifts an RTD
or thermistor reading and, with a long thin thermocouple cable, the
thermocouple reading too. The firmware measures with its own current on and off
and removes the effect. Thermistors above about 2 MΩ cannot be measured.

### Smaller points

- J5 has only SWDIO and SWCLK; GND, 3V3 and NRST must come from elsewhere.
- There is no LED and no UART connector; SWD is the only window when USB fails.

## Pins

| Pin | Use |
|---|---|
| PA5, PA6, PA7, PB0 | SPI1 SCLK, MISO, MOSI and chip select of the ADS122S14 |
| PA11, PA12 | USB D−, D+ |
| PA13, PA14 | SWD (J5) |
| PA9, PA8 | GPIO_1, GPIO_2 on J7, unused by the firmware |
| PB8, PB9 | CAN transceiver (see above) |
| PH0, PH1 / PC14 | 8 MHz crystal Y2 / 32.768 kHz oscillator Y1 |
| PH3 | BOOT0: jumper J6 starts ST's ROM loader (USB DFU) |

| ADC input | Net |
|---|---|
| AIN0, AIN1 | R6, cold-junction RTD |
| AIN2, AIN3 | IN_N, IN_P at the screw terminals J2 |
| AIN5, AIN7 | TS_P, TS_N behind RN1 (100 Ω) |
| AIN4, AIN6 | the same two nets again: spares, setting `backup_inputs` |

## Sensors

| Sensor | Range | Notes |
|---|---|---|
| Thermocouple B E J K N R S T | the type's NIST range | type B is not usable near room temperature |
| RTD, platinum 3850 | −200 to 850 °C | R0 10 to 2000 Ω (Pt100, Pt1000) |
| NTC thermistor | −100 to 350 °C, 1 Ω to 2 MΩ | Beta or Steinhart-Hart |

If the 8 MHz crystal fails, the firmware runs from the internal oscillator and
says so in the status.
