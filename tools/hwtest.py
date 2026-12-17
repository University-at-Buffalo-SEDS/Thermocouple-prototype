"""Hardware test firmware (HwTest/, docs/hardware-tests.md): the list of tests
behind `./build.py hwtest`, and the reader that takes its report out of RAM
over SWD and turns it into an exit code."""

from __future__ import annotations

import re
import struct
import time
from dataclasses import dataclass
from typing import Callable, Iterable, Optional

PROJECT = "TC-HwTest"
BUILD_DIR = "HwTest"
START = "HWTEST START"
RESULT_RE = re.compile(r"HWTEST RESULT: (PASS|FAIL|INCOMPLETE)\b")
EXIT_CODES = {"PASS": 0, "FAIL": 1, "INCOMPLETE": 3}


@dataclass(frozen=True)
class HwTest:
    name: str
    help: str
    needs: str = ""  # external set-up; such tests are not part of --all


# Same names and order as TC_HWTEST_NAMES in HwTest/CMakeLists.txt and
# s_tests[] in HwTest/Src/main.c (tests/test_tools.py).
TESTS = (
    HwTest("mcu", "MCU: ID, 8 MHz crystal, 48 MHz clock, option bytes, all RAM, SHA-256 unit, 3V3, temperature."),
    HwTest("lse", "32.768 kHz oscillator Y1: runs, and agrees with the 8 MHz crystal."),
    HwTest("adc", "ADS122S14: SPI with CRC, registers, offset and noise with shorted inputs, die temperature."),
    HwTest("supply", "3V3 and 3V3A rails, measured by the MCU and the ADC."),
    HwTest("input", "Sensor terminals: bias resistors, RN1, every ADC input pin. With or without a sensor. "
                    "Then prints the terminal voltage."),
    HwTest("cj", "Cold-junction RTD R6: connected, and whether it has been given a return path."),
    HwTest("can", "CAN transceiver U1: 200 short pulses echoed. A bus may be connected."),
    HwTest("gpio", "J7 GPIOs: shorts to GND, to 3V3 and to each other. Nothing may be plugged into J7."),
    HwTest("usb", "USB-C: a computer enumerates the board.",
           "a USB data cable to a computer, and no battery: VBUS and VBAT are one net"),
)
NAMES = tuple(test.name for test in TESTS)


def select(wanted: Iterable[str], everything: bool) -> list[str]:
    """Chosen tests in firmware order. --all adds every test that needs no wiring."""
    chosen = set(wanted)
    if everything:
        chosen |= {test.name for test in TESTS if not test.needs}
    return [name for name in NAMES if name in chosen]


def needs(names: Iterable[str]) -> list[str]:
    chosen = set(names)
    return [f"{test.name}: {test.needs}" for test in TESTS if test.name in chosen and test.needs]


def timeout_for(names: Iterable[str]) -> float:
    """Generous: a hung test costs 4 s until the watchdog moves on."""
    return 20.0 + sum(20.0 if name == "usb" else 8.0 for name in names)


# ---- the log ring (Common/Inc/swd_link.h): SEGGER RTT layout, up channel 0
LINK_HEADER = 128
LOG_SIZE = 4096
READ_SIZE = LINK_HEADER + LOG_SIZE


class LogReader:
    """New log text from successive snapshots of the ring. Only reads memory:
    the firmware then keeps the newest 4 KiB by itself."""

    def __init__(self) -> None:
        self.seen = 0  # bytes already returned

    def feed(self, snapshot: bytes) -> str:
        if len(snapshot) < READ_SIZE or snapshot[:10] != b"SEGGER RTT":
            return ""  # not set up yet
        total, = struct.unpack_from("<I", snapshot, 124)
        if total < self.seen:
            self.seen = 0  # the board restarted
        new = total - self.seen
        text = ""
        if new >= LOG_SIZE:
            text = "\n... (text lost) ...\n"
            new = LOG_SIZE - 1
        at = total % LOG_SIZE
        ring = snapshot[LINK_HEADER:READ_SIZE]
        newest_last = ring[at:] + ring[:at]
        self.seen = total
        return text + newest_last[LOG_SIZE - new:].decode("ascii", "replace")


def monitor(read: Callable[[], bytes], timeout: float, follow: bool = False, echo: Callable[[str], None] = print,
            clock: Callable[[], float] = time.monotonic) -> Optional[str]:
    """Echoes the report. Returns the verdict, or None when it never came.
    Only a result after the start banner counts."""
    log = LogReader()
    started, verdict, pending = False, None, ""
    deadline = clock() + timeout
    while (follow and verdict is not None) or clock() < deadline:
        pending += log.feed(read())
        *lines, pending = pending.split("\n")
        for line in (raw.rstrip("\r") for raw in lines):
            started = started or START in line
            if not started:
                continue
            echo(line)
            match = RESULT_RE.search(line)
            if match and verdict is None:
                verdict = match.group(1)
                if not follow:
                    return verdict
    return verdict
