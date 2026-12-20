"""Hardware test firmware (HwTest/, docs/hardware-tests.md) on SEDS SparkCore:
the tests and benchmarks of HwTest/board.json behind `./build.py hwtest`, and
the command line of SparkCore's host tool that resets the board and shows its
report over SWD."""

from __future__ import annotations

import json
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "HwTest" / "board.json"
PROJECT = "TC-HwTest"
BUILD_DIR = "HwTest"
# SparkCore's host tool: 0 PASS, 1 FAIL, 3 INCOMPLETE, 4 no verdict.
EXIT_TEXT = {0: "PASS", 1: "FAIL", 3: "INCOMPLETE"}


@dataclass(frozen=True)
class HwTest:
    name: str
    help: str
    needs: str = ""  # external set-up; such tests are not part of --all
    only_by_name: bool = False


@dataclass(frozen=True)
class Bench:
    name: str
    help: str


def _manifest() -> dict:
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


TESTS = tuple(HwTest(t["name"], t["help"], t.get("needs", ""), bool(t.get("only_by_name")))
              for t in _manifest()["tests"])
NAMES = tuple(test.name for test in TESTS)
BENCHES = tuple(Bench(b["name"], b["help"]) for b in _manifest().get("benchmarks", []))
BENCH_NAMES = tuple(b.name for b in BENCHES)


def select(wanted: Iterable[str], everything: bool) -> list[str]:
    """Chosen tests in manifest order. --all adds every test that needs no wiring."""
    chosen = set(wanted)
    if everything:
        chosen |= {test.name for test in TESTS if not test.needs and not test.only_by_name}
    return [name for name in NAMES if name in chosen]


def select_benches(wanted: Iterable[str], everything: bool) -> list[str]:
    chosen = set(wanted)
    unknown = chosen - set(BENCH_NAMES)
    if unknown:
        raise ValueError(f"unknown benchmark {', '.join(sorted(unknown))}; there are: {', '.join(BENCH_NAMES)}")
    return [name for name in BENCH_NAMES if everything or name in chosen]


def needs(names: Iterable[str]) -> list[str]:
    chosen = set(names)
    return [f"{test.name}: {test.needs}" for test in TESTS if test.name in chosen and test.needs]


def sparkcore_dir(build_dir: Path) -> Path:
    """Where HwTest/CMakeLists.txt found SparkCore (pinned, or --sparkcore)."""
    marker = build_dir / "sparkcore_dir.txt"
    if not marker.is_file():
        raise FileNotFoundError(f"{marker} is missing: build the hardware test first")
    return Path(marker.read_text(encoding="utf-8").strip())


def host_command(spark: Path, names: list[str], benches: list[str], plain: bool, follow: bool,
                 connect: str = "", runs: Path = ROOT / "build" / BUILD_DIR / "runs") -> list[str]:
    """SparkCore's `run`: resets the board through OpenOCD, shows the live
    view (or plain text) and saves the run as text and JSON."""
    cmd = [sys.executable, str(spark / "tools" / "sparkcore.py"), "run", "--board", str(MANIFEST.parent),
           *names, "--runs", str(runs)]
    if benches:
        cmd += ["--bench", *benches]
    if plain:
        cmd.append("--plain")
    if follow:
        cmd.append("--follow")
    if connect:
        cmd += ["--connect", connect]
    return cmd
