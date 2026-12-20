# Host protocol

The same frames run over USB (CDC-ACM) and over the SWD link. All numbers are
little-endian; floats are IEEE 754 single precision, NaN meaning "no value".
`Common/Inc/protocol.h` and `ui/src/proto.rs` implement it, and both are tested
against the bytes in `tests/golden/`.

## 1. Framing

```
A5 5A  length(u16)  type(u8) seq(u8) body...  CRC32(u32)     data
A7 7A  length(u16)  ASCII text                               log text (USB only)
```

`length` counts everything after itself, at most 640. The CRC is the zlib
CRC-32 of type, seq and body. After noise a receiver scans on from the next
byte. A reply carries the sequence number of its request.

## 2. SWD link

Two RTT channels in RAM at `0x20000400` (SEGGER's control block layout), read
by the probe while the CPU runs:

| Channel | Direction | Contents |
|---|---|---|
| 0 `log`, 4 KiB | board to host | plain text; keeps the newest 4 KiB when nobody reads |
| 1 `link`, 4 KiB | board to host | data frames; only while a host is attached |
| 0, 16 bytes | host to board | keys (`r`: run the hardware test again) |
| 1, 1 KiB | host to board | data frames |

A host on channel 1 changes the word `host_beat` (offset 120) at least once a
second; after 2 s without a change the board considers it gone. The word at offset 124
counts all log bytes written, so a reader that only looks can tell what it
missed. Channel 0 also works with any RTT viewer.

## 3. Messages

Board to host. STATUS (1 Hz) and SAMPLE (every reading, or every `report_ms`)
are also sent unasked.

| Type | Body |
|---|---|
| `01` STATUS | 76 bytes, below |
| `02` SAMPLE | 48 bytes, below |
| `03` CONFIG | 64 bytes, below |
| `04` ACK | request type, status: 0 ok, 1 bad message, 2 bad value, 3 not possible now, 4 in use but not stored |
| `05` REGS | the ADC's 16 registers |
| `06` OTA | op, status, running slot, target slot (FF none), u32 expected offset, u32 largest chunk, u32 target address, 8 spare |
| `07` CRASH | empty, or the 64-byte record (`crash_record_t` in `Common/Inc/board.h`) |

Host to board:

| Type | Body |
|---|---|
| `81` GET | the type wanted: 01, 02, 03, 05 or 07 |
| `82` SET_CONFIG | CONFIG |
| `83` COMMAND | 1 reboot, 2 confirm image, 3 default settings, 4 trim current + f32 ohm, 5 zero thermocouple, 6 clear crash |
| `86` OTA request | 1 begin + u32 size + u8 kind; 2 chunk + u32 offset + data (multiple of 16 except the last); 3 finish + u8 more; 4 abort; 5 status |

**STATUS**: u32 uptime ms, application version (major, minor, patch, 0 from the
top byte down), bootloader version, reset flags (RCC_CSR), flags, clock Hz;
u8 protocol version, slot, boot attempts, ADC ID, ADC revision, last ADC error,
failed set-up steps, 0; f32 MCU °C, 3V3; u32 ADC frames, ADC CRC errors, ADC
starts, readings; u32 × 3 UID; u32 × 2 version in slots A and B, FFFFFFFF where
nothing can be started.

STATUS flags: bit 0 crystal ok, 1 48 MHz, 2 boot info, 3 USB configured, 4 USB
open, 5 SWD host, 6 crash record, 7 watchdog, 8 settings stored, 9 settings
flash ok, 10 USB started, 11 image confirmed, 12 signed updates only, 13 chip
at or above 70 °C, 14 this start follows a power-down for heat, 15 the
bootloader slowed down for heat on this start, 16 critical (95 °C): the board
is about to power down, 17 a first stage started a bootloader copy, 18 it is
copy B (else A), 19 that copy is on its trial start.

**OTA**: kind 0 is an application image linked for the target slot, kind 1 a
LaunchCore bundle with a bootloader and nothing else. After finish the board
restarts within a second. To install both with one restart, send the
application first and finish it with more = 1, then the bootloader with more = 0;
if that does not follow within 30 s, or is aborted, the board restarts into the
new application. Status: 0 ok, 1 bad message, 2 not possible now (on trial), 3 wrong
offset, 4 too large, 5 flash error, 6 rejected, 7 internal, 8 linked for the
other slot, 9 bootloader not newer than the present one.

**SAMPLE**: u32 sequence, time ms, faults; u8 sensor, thermocouple type, cold
junction used, resistance range; f32 °C, µV, ohm, cold junction °C, ADC die °C,
AVDD, DVDD; i32 raw code. For a thermocouple, ohm is the loop resistance.

Faults: 1 ADC silent, 2 open, 4 short, 8 out of range, 16 board RTD unusable,
32 ADC supply, 64 ADC reset itself. With 1, 2, 4 or 8 there is no temperature.

**CONFIG**: u8 version (1), sensor, thermocouple type (B E J K N R S T), cold
junction (0 ADC, 1 board RTD, 2 fixed), spare inputs, average; u16 report_ms;
f32 × 12 in the order of `tc-ui config show`; u32 0; u32 CRC-32 of the first 60
bytes. The same 64 bytes are stored in flash.
