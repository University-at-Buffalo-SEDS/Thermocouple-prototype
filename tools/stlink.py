"""STM32CubeProgrammer / ST-Link helpers shared by build.py and tests.

Pure functions build command lines; nothing here talks to hardware except
`probe_device_id`, which runs the CLI.
"""

from __future__ import annotations

import glob
import os
import re
import shlex
import shutil
import subprocess
from pathlib import Path
from typing import Callable, Optional, Sequence

STM32U535_DEVICE_ID = 0x455
# NRST is not on J5, so the reset is the software one. Starting from a reset
# also stops the watchdog, which would otherwise interrupt the flashing.
DEFAULT_CONNECT = "port=SWD mode=NORMAL reset=SWrst"

CLI_NAMES = ("STM32_Programmer_CLI", "STM32ProgrammerCLI")
CLI_DEFAULT_LOCATIONS = (
    "/Applications/STMicroelectronics/STM32Cube/STM32CubeProgrammer/STM32CubeProgrammer.app/"
    "Contents/MacOs/bin/STM32_Programmer_CLI",
    "/opt/ST/STM32CubeCLT_*/STM32CubeProgrammer/bin/STM32_Programmer_CLI",
    os.path.expanduser("~/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/STM32_Programmer_CLI"),
    "/usr/local/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/STM32_Programmer_CLI",
    "C:/Program Files/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/STM32_Programmer_CLI.exe",
    "C:/ST/STM32CubeCLT_*/STM32CubeProgrammer/bin/STM32_Programmer_CLI.exe",
)

def _version_key(path: str) -> tuple:
    return tuple(int(n) for n in re.findall(r"\d+", path))


def find_programmer_cli(explicit: Optional[str] = None,
                        env: Optional[dict] = None,
                        which: Callable[[str], Optional[str]] = shutil.which,
                        locations: Sequence[str] = CLI_DEFAULT_LOCATIONS,
                        exists: Callable[[str], bool] = os.path.isfile) -> Optional[str]:
    """--stm32prog-cli, then $STM32_PROGRAMMER_CLI, then PATH, then default installs."""
    env = os.environ if env is None else env
    if explicit:
        return explicit
    if env.get("STM32_PROGRAMMER_CLI"):
        return env["STM32_PROGRAMMER_CLI"]
    for name in CLI_NAMES:
        found = which(name)
        if found:
            return found
    for pattern in locations:
        matches = sorted(glob.glob(pattern), key=_version_key, reverse=True) if "*" in pattern \
            else [pattern]
        for match in matches:
            if exists(match):
                return match
    return None


def connect_args(connect: str) -> list[str]:
    """`-c port=SWD mode=UR` -> ['-c', 'port=SWD', 'mode=UR']."""
    parts = shlex.split(connect)
    if not parts:
        raise ValueError("empty STM32_Programmer_CLI connect string")
    return ["-c", *parts]


def probe_command(cli: str, connect: str) -> list[str]:
    return [cli, *connect_args(connect)]


def parse_device_id(output: str) -> Optional[int]:
    clean = re.sub(r"\x1b\[[0-9;]*m", "", output)
    found = re.search(r"Device ID\s*:\s*(0x[0-9a-fA-F]+)", clean)
    return int(found.group(1), 16) if found else None


def probe_device_id(cli: str, connect: str, runner=None) -> tuple[Optional[int], str]:
    runner = runner or subprocess.run
    result = runner(probe_command(cli, connect), capture_output=True, text=True, timeout=60)
    output = (result.stdout or "") + (result.stderr or "")
    return (parse_device_id(output) if result.returncode == 0 else None), output


def write_command(cli: str, connect: str, files: Sequence[tuple[Path, int]], reset: bool = True) -> list[str]:
    """Write (which erases the pages it touches) and verify each file, then reset."""
    cmd = [cli, *connect_args(connect)]
    for path, address in files:
        cmd += ["-w", str(path), f"0x{address:08X}", "-v"]
    if reset:
        cmd.append("-rst")
    return cmd


def reset_command(cli: str) -> list[str]:
    """One software reset, nothing else."""
    return [cli, "-c", "port=SWD", "mode=HOTPLUG", "-rst"]


def read_command(cli: str, address: int, size: int, output: Path) -> list[str]:
    """Reads memory while the CPU runs on (HOTPLUG: no reset, no halt)."""
    return [cli, "-c", "port=SWD", "mode=HOTPLUG", "-u", f"0x{address:08X}", f"0x{size:X}", str(output)]
