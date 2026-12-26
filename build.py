#!/usr/bin/env python3
"""
Build, flash, test and package helper for the Thermocouple Prototype (STM32U535).

Everything lives in internal flash: the LaunchCore bootloader at 0x08000000 and
the application in slot A (0x08008000) or B (0x08040000). One ST-Link on J5 is
enough for flashing, the hardware test, live data and updates; USB is optional.

Signing: Debug builds a no-sign bench bootloader and unsigned images. Release
builds a signing bootloader and signs both images with the SEDS team key, asking
for its passphrase once per build. --sign / --no-sign override this.

Examples
  ./build.py hwtest --all --run          # test a new board before anything else
  ./build.py hwtest --adc --input --run  # ... or one part at a time (hwtest -h lists them)
  ./build.py hwtest --full --run         # ... or everything, with the wiring it needs
  ./build.py flash                       # build, then bootloader + application over SWD
  ./build.py flash --dry-run             # print the commands, touch nothing
  ./build.py ui                          # the desktop UI
  ./build.py ui -- -t swd monitor        # its command line
  ./build.py ota --swd                   # update through the running firmware, over SWD
  ./build.py ota --port /dev/cu.usbmodem1201
  ./build.py ota --swd --bootloader-version 4   # a newer bootloader goes along by itself
  ./build.py build --release --app-version 1.2.0
  ./build.py test
  ./build.py clean

Only Python's standard library is needed.
"""
from __future__ import annotations

import argparse
import glob
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional

REPO_ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(REPO_ROOT / "tools"))

import hwtest  # noqa: E402
import stlink  # noqa: E402
from lc_formats import FormatError, parse_image_header  # noqa: E402

PROJECT = "Thermocouple-Prototype"
BOOTLOADER_BIN = f"{PROJECT}Bootloader.bin"
FACTORY = f"{PROJECT}.factory.bin"
BOOTLOADER_HEX = f"{PROJECT}.bootloader.hex"  # first stage and both copies, for SWD
SLOT_IMAGES = {slot: f"{PROJECT}.slot{slot}.launchcore.img" for slot in "AB"}
PACKAGE = f"{PROJECT}.seds"
ARTIFACTS = (BOOTLOADER_BIN, *SLOT_IMAGES.values(), FACTORY, BOOTLOADER_HEX, PACKAGE)
CUBECLT_GCC_GLOB = "/opt/ST/STM32CubeCLT_*/GNU-tools-for-STM32/bin"
UI_DIR = REPO_ROOT / "ui"

# Rollback test images must reset before the earliest link-up confirmation,
# BOOT_CONFIRM_LINK_MIN_MS in App/Inc/boot_confirm.h.
TEST_CRASH_MIN_MS = 1000
TEST_CRASH_MAX_MS = 4999


@dataclass(frozen=True)
class UI:
    emoji: str = "auto"  # auto | on | off

    def say(self, kind: str, msg: str) -> None:
        fancy = self.emoji == "on" or (
            self.emoji == "auto" and "utf" in (sys.stdout.encoding or "").lower() and sys.stdout.isatty())
        symbols = ({"ok": "✅", "warn": "⚠️ ", "err": "❌", "run": "▶️ ", "info": "ℹ️ "} if fancy else
                   {"ok": "[OK]", "warn": "[WARN]", "err": "[ERR]", "run": "[RUN]", "info": "[INFO]"})
        print(f"{symbols[kind]} {msg}", flush=True)


class FriendlyError(RuntimeError):
    pass


def run(ui: UI, cmd: list, cwd: Optional[Path] = None, env: Optional[dict] = None) -> None:
    ui.say("run", " ".join(shlex.quote(str(c)) for c in cmd))
    try:
        code = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env).returncode
    except FileNotFoundError:
        raise FriendlyError(f"Command not found: {cmd[0]}\nMake sure it is installed and on PATH.")
    if code:
        raise FriendlyError(f"{Path(str(cmd[0])).name} failed (exit {code}). See the output above.")


# ------------------------------------------------------------------ flash map

@dataclass(frozen=True)
class Layout:
    """Literals of Bootloader/board_config.h."""
    flash_base: int
    first_stage_size: int
    slot_a: int
    slot_a_size: int
    slot_b: int
    copy_a: int
    copy_b: int
    copy_size: int
    metadata0: int
    metadata1: int
    metadata_size: int
    persist: int
    persist_size: int
    swd_link: int


def load_layout(path: Path = REPO_ROOT / "Bootloader" / "board_config.h") -> Layout:
    text = path.read_text(encoding="utf-8")

    def macro(name: str) -> int:
        found = re.findall(rf"(?m)^[ \t]*#define[ \t]+{name}[ \t]+(0x[0-9A-Fa-f]+|[0-9]+)[uUlL]*[ \t]*(?:/[/*].*)?$", text)
        if len(found) != 1:
            raise FriendlyError(f"{path.name} must define {name} exactly once, as a number")
        return int(found[0], 0)

    return Layout(macro("LAUNCHCORE_INTERNAL_FLASH_BASE"), macro("LAUNCHCORE_BOOTLOADER_SIZE"),
                  macro("BOARD_SLOT_A_BASE"), macro("BOARD_SLOT_A_SIZE"), macro("BOARD_SLOT_B_BASE"),
                  macro("BOARD_BOOTLOADER_COPY_A_BASE"), macro("BOARD_BOOTLOADER_COPY_B_BASE"),
                  macro("BOARD_BOOTLOADER_COPY_SIZE"), macro("BOARD_METADATA0_BASE"), macro("BOARD_METADATA1_BASE"),
                  macro("LAUNCHCORE_FLASH_ERASE_SIZE"), macro("BOARD_PERSIST_BASE"), macro("BOARD_PERSIST_SIZE"),
                  macro("BOARD_RAM_SWD_LINK"))


# ---------------------------------------------------------------------- build

@dataclass
class BuildOptions:
    build_type: str = "Debug"
    app_version: Optional[str] = None
    bootloader_version: Optional[int] = None
    sign: Optional[bool] = None  # None: Debug unsigned, Release signed
    signing_key: Optional[Path] = None
    public_keys: list = field(default_factory=list)
    watchdog: bool = True
    test_crash_after_ms: int = 0
    launchcore: Optional[Path] = None  # None: the pinned release
    generator: str = "Ninja"
    toolchain: Optional[Path] = None

    @property
    def build_dir(self) -> Path:
        return REPO_ROOT / "build" / self.build_type

    @property
    def signing(self) -> bool:
        return self.build_type != "Debug" if self.sign is None else self.sign


def toolchain_file(given: Optional[Path]) -> Path:
    return given or REPO_ROOT / "cmake" / "gcc-arm-none-eabi.cmake"


def launchcore_choice(text: str) -> Optional[Path]:
    if text == "pinned":
        return None
    path = Path(text).expanduser().resolve()
    if not (path / "cmake" / "launchcore_stm32.cmake").is_file():
        raise argparse.ArgumentTypeError(f"{path} is not a LaunchCore checkout")
    return path


def options_from_args(args: argparse.Namespace) -> BuildOptions:
    def file_of(flag: str, text: Optional[str]) -> Optional[Path]:
        if not text:
            return None
        path = Path(text).expanduser().resolve()
        if not path.is_file():
            raise FriendlyError(f"{flag} {path} does not exist")
        return path

    version = args.app_version
    if version is not None and not (re.fullmatch(r"\d+\.\d+\.\d+", version) and
                                    all(int(part) <= 255 for part in version.split("."))):
        raise FriendlyError(f"--app-version {version!r} must be MAJOR.MINOR.PATCH, each at most 255")
    if args.bootloader_version is not None and args.bootloader_version < 3:
        raise FriendlyError("--bootloader-version must be 3 or more (LaunchCore 3.0)")
    crash = args.test_crash_after_ms
    if crash and not TEST_CRASH_MIN_MS <= crash <= TEST_CRASH_MAX_MS:
        raise FriendlyError(f"--test-crash-after-ms must be {TEST_CRASH_MIN_MS}..{TEST_CRASH_MAX_MS}, "
                            "so that it crashes before it confirms itself")
    if (args.signing_key or args.public_key) and args.sign is False:
        raise FriendlyError("--signing-key and --public-key do not go with --no-sign")
    return BuildOptions(
        build_type="Release" if args.release else "Debug", app_version=version,
        bootloader_version=args.bootloader_version, sign=args.sign,
        signing_key=file_of("--signing-key", args.signing_key),
        public_keys=[file_of("--public-key", path) for path in args.public_key or []],
        watchdog=not args.no_watchdog, test_crash_after_ms=crash,
        launchcore=args.launchcore, generator=args.generator,
        toolchain=file_of("--toolchain", args.toolchain))


def configure_command(o: BuildOptions) -> list[str]:
    cmd = ["cmake", "-S", str(REPO_ROOT), "-B", str(o.build_dir), "-G", o.generator,
           f"-DCMAKE_TOOLCHAIN_FILE={toolchain_file(o.toolchain)}", f"-DCMAKE_BUILD_TYPE={o.build_type}",
           # Always given, so nothing lingers in the cache from an earlier build.
           f"-DENABLE_BOARD_WATCHDOG={'ON' if o.watchdog else 'OFF'}",
           f"-DTC_SIGNING={'ON' if o.signing else 'OFF'}",
           f"-DTC_SIGNING_KEY_FILE={o.signing_key or ''}",
           f"-DTC_SIGNING_PUBLIC_KEYS={';'.join(map(str, o.public_keys))}",
           f"-DTC_TEST_CRASH_AFTER_MS={o.test_crash_after_ms}",
           f"-DFETCHCONTENT_SOURCE_DIR_SEDSLAUNCHCORE={o.launchcore or ''}",
           f"-DPython3_EXECUTABLE={sys.executable}"]
    # Without a value: back to the default in CMakeLists.txt, not the last build's.
    for name, value in (("LAUNCHCORE_APP_VERSION", o.app_version), ("TC_BOOTLOADER_VERSION", o.bootloader_version)):
        cmd.append(f"-U{name}" if value is None else f"-D{name}={value}")
    return cmd


def toolchain_env() -> dict:
    """PATH with the Arm compiler; STM32CubeCLT's is used when there is none."""
    env = dict(os.environ)
    if shutil.which("arm-none-eabi-gcc", path=env.get("PATH")):
        return env
    for folder in sorted(glob.glob(CUBECLT_GCC_GLOB), key=lambda p: [int(n) for n in re.findall(r"\d+", p)], reverse=True):
        if (Path(folder) / "arm-none-eabi-gcc").exists():
            env["PATH"] = folder + os.pathsep + env.get("PATH", "")
            return env
    raise FriendlyError("arm-none-eabi-gcc not found. Install the Arm GNU toolchain or STM32CubeCLT.")


def do_build(ui: UI, o: BuildOptions) -> Path:
    env = toolchain_env()
    if o.launchcore:
        ui.say("warn", f"LaunchCore from {o.launchcore}, not the pinned release")
    run(ui, configure_command(o), env=env)
    run(ui, ["cmake", "--build", o.build_dir, "--parallel"], env=env)
    summarize(ui, o.build_dir)
    return o.build_dir


def summarize(ui: UI, build_dir: Path) -> None:
    for name in ARTIFACTS:
        path = require_artifact(build_dir, name)
        note = ""
        if name in SLOT_IMAGES.values():
            try:
                header = parse_image_header(path.read_bytes())
            except FormatError as error:
                raise FriendlyError(f"{name}: {error}")
            note = f"  version {header.version}, {'signed' if header.signed else 'UNSIGNED'}"
        ui.say("ok", f"{path.relative_to(REPO_ROOT)}  {path.stat().st_size / 1024:.1f} KiB{note}")


def require_artifact(build_dir: Path, name: str) -> Path:
    path = build_dir / name
    if not path.is_file():
        raise FriendlyError(f"{path} is missing. Run ./build.py build{' --release' if build_dir.name == 'Release' else ''} first.")
    return path


# ---------------------------------------------------------------------- flash

def require_cli(args: argparse.Namespace) -> str:
    cli = stlink.find_programmer_cli(args.stm32prog_cli)
    if not cli:
        raise FriendlyError("STM32_Programmer_CLI not found. Install STM32CubeProgrammer, or pass --stm32prog-cli.")
    return cli


def check_chip(cli: str, connect: str) -> None:
    """Refuse to erase some other board that happens to be on the probe."""
    found, output = stlink.probe_device_id(cli, connect)
    if found is None:
        raise FriendlyError("No chip answers over SWD. Check J5 (1 SWDIO, 2 SWCLK), a common GND (not on J5) and the "
                            f"board's power.\n{output.strip()}")
    if found != stlink.STM32U535_DEVICE_ID:
        raise FriendlyError(f"The chip on the ST-Link has ID 0x{found:03X}, not 0x{stlink.STM32U535_DEVICE_ID:03X} "
                            "(STM32U535). Wrong board? Nothing was written.")


def flash_files(stage: str, erase_persist: bool, build_dir: Path, layout: Layout, tmp: Path) -> list[tuple[Path, int]]:
    """What to write where, all cut from the factory image. 'bootloader' is the
    first stage and both bootloader copies (marked CONFIRMED); 'app' is slot A
    and both boot records, so the board starts slot A; 'all' is everything."""
    files: list[tuple[Path, int]] = []
    if stage == "all":
        files.append((require_artifact(build_dir, FACTORY), layout.flash_base))
    else:
        factory = require_artifact(build_dir, FACTORY).read_bytes()
        parts = {
            "bootloader": (("first-stage", layout.flash_base, layout.first_stage_size),
                           ("bootloader-copy-a", layout.copy_a, layout.copy_size),
                           ("bootloader-copy-b", layout.copy_b, layout.copy_size)),
            "app": (("slot-a", layout.slot_a, layout.slot_a_size),
                    ("boot-records", layout.metadata0, layout.metadata1 + layout.metadata_size - layout.metadata0)),
        }[stage]
        for name, base, size in parts:
            at = base - layout.flash_base
            if at + size > len(factory):
                raise FriendlyError(f"{FACTORY} ends before {name} (0x{base:08X}); build again")
            part = tmp / f"{name}.bin"
            part.write_bytes(factory[at:at + size])
            files.append((part, base))
    if erase_persist:
        blank = tmp / "blank-settings.bin"
        blank.write_bytes(b"\xff" * layout.persist_size)
        files.append((blank, layout.persist))
    return files


def do_flash(ui: UI, args: argparse.Namespace) -> int:
    options = options_from_args(args)
    build_dir = options.build_dir if args.no_build else do_build(ui, options)
    cli = require_cli(args)
    with tempfile.TemporaryDirectory(prefix="tc-flash-") as tmp:
        files = flash_files(args.stage, args.erase_persist, build_dir, load_layout(), Path(tmp))
        cmd = stlink.write_command(cli, args.stm32prog_connect, files)
        if args.dry_run:
            ui.say("info", "dry run, nothing is written:")
            print(" ".join(shlex.quote(str(c)) for c in cmd))
            return 0
        check_chip(cli, args.stm32prog_connect)
        run(ui, cmd)
    ui.say("ok", "Flashed. Settings were " + ("erased." if args.erase_persist else "kept."))
    ui.say("info", "Look at it with ./build.py ui (or: ./build.py ui -- -t swd status)")
    return 0


# --------------------------------------------------------------- hardware test

def hwtest_board(argv: list[str]):
    """SparkCore's BoardTests for HwTest/board.json, from --sparkcore DIR, $SPARKCORE_DIR
    or the pinned commit (fetched into .deps/ on first use)."""
    pre = argparse.ArgumentParser(add_help=False)
    pre.add_argument("--sparkcore")
    known, _ = pre.parse_known_args(argv)
    given = Path(known.sparkcore) if known.sparkcore else None
    if "-h" in argv or "--help" in argv:  # help without a network: the short list from board.json
        try:
            hwtest.find_sparkcore(given, fetch=False, quiet=True)
        except LookupError:
            print(hwtest.offline_help())
            raise SystemExit(0) from None
    try:
        return hwtest.board(given)
    except LookupError as error:
        raise FriendlyError(str(error)) from None


def hwtest_parser(board) -> argparse.ArgumentParser:
    """./build.py hwtest: the options every SparkCore board has (from SparkCore), and this board's own."""
    sp = argparse.ArgumentParser(
        prog="build.py hwtest", formatter_class=argparse.RawDescriptionHelpFormatter,
        description="Builds test firmware (SEDS SparkCore) with the chosen tests. With --run it is flashed over\n"
                    "SWD and SparkCore's live view shows every test and step; no USB or serial port\n"
                    "is needed. The tests are listed in HwTest/board.json. Details: docs/hardware-tests.md.",
        epilog="Exit code with --run: 0 pass, 1 fail or no answer, 3 incomplete (a test was skipped).\n\n"
               "  ./build.py hwtest --adc --input --run\n"
               "  ./build.py hwtest --all --run\n"
               "  ./build.py hwtest --all --all-bench --run\n"
               "  ./build.py hwtest --full --run        (everything; needs the wiring)")
    board.add_arguments(sp)
    sp.add_argument("--run", action="store_true", help="flash it and show the report")
    sp.add_argument("--sparkcore", metavar="DIR", help="use this SparkCore checkout instead of the pinned one")
    probe_flags(sp)
    return sp


def do_hwtest(ui: UI, args: argparse.Namespace) -> int:
    argv = list(getattr(args, "hwtest_argv", []))
    board = hwtest_board(argv)
    h = hwtest_parser(board).parse_args(argv)
    try:
        names, benches = board.chosen(h)
    except ValueError as error:
        raise FriendlyError(str(error)) from None
    if not names:
        raise FriendlyError("Choose what to test, e.g. ./build.py hwtest --adc --input, or --all. "
                            "./build.py hwtest -h lists the tests.")
    build_dir = REPO_ROOT / "build" / hwtest.BUILD_DIR
    toolchain = Path(args.toolchain).expanduser().resolve() if args.toolchain else None
    env = toolchain_env()
    configure = ["cmake", "-S", REPO_ROOT / "HwTest", "-B", build_dir, "-G", args.generator,
                 f"-DCMAKE_TOOLCHAIN_FILE={toolchain_file(toolchain)}", "-DCMAKE_BUILD_TYPE=Release",
                 f"-DTC_HWTEST={';'.join(names)}", f"-DTC_BENCH={';'.join(benches)}",
                 f"-DFETCHCONTENT_SOURCE_DIR_SEDSSPARKCORE={board.sparkcore_dir}"]
    run(ui, configure, env=env)
    run(ui, ["cmake", "--build", build_dir, "--parallel"], env=env)
    image = require_artifact(build_dir, f"{board.manifest.project}.bin")
    for need in board.needs(names):
        ui.say("warn", f"needs {need}")
    with_benches = f", benchmarks: {' '.join(benches)}" if benches else ""
    if not h.run and not h.dry_run:
        ui.say("ok", f"Built {image.relative_to(REPO_ROOT)} with: {' '.join(names)}{with_benches}. "
                     "Add --run to flash and run it.")
        return 0
    layout = load_layout()
    cli = require_cli(h)
    cmd = stlink.write_command(cli, h.stm32prog_connect, [(image, layout.flash_base)])
    plain = h.no_tui or not sys.stdout.isatty()
    connect = "" if h.stm32prog_connect == stlink.DEFAULT_CONNECT else h.stm32prog_connect
    host = board.run_command(names, benches, build_dir / "runs", connect=connect, plain=plain, follow=h.follow)
    if h.dry_run:
        print(" ".join(shlex.quote(str(c)) for c in cmd))
        print(" ".join(shlex.quote(str(c)) for c in host))
        return 0
    check_chip(cli, h.stm32prog_connect)
    ui.say("info", "This replaces the first stage and the start of slot A; a full ./build.py flash puts them back. "
                   "Settings stay.")
    run(ui, cmd)
    code = subprocess.run(host, stdin=None if sys.stdin.isatty() else subprocess.DEVNULL).returncode
    verdict = board.verdict(code)
    if verdict is None:
        ui.say("err", "No result. The firmware did not start, or SWD was lost: check the board's power. "
                      "SparkCore's host tool needs OpenOCD (brew install open-ocd).")
        return 1
    ui.say({"PASS": "ok", "FAIL": "err"}.get(verdict, "warn"), f"Hardware test: {verdict}")
    ui.say("info", f"The run is saved in {(build_dir / 'runs').relative_to(REPO_ROOT)}; compare two with "
                   f"{board.compare_hint(build_dir / 'runs')}. Next: ./build.py flash")
    return code


# ---------------------------------------------------------------- host client

def cargo_command(*args: str) -> list[str]:
    if not shutil.which("cargo"):
        raise FriendlyError("cargo not found. Install Rust from https://rustup.rs to build the host UI.")
    return ["cargo", *args, "--manifest-path", str(UI_DIR / "Cargo.toml")]


def do_ui(ui: UI, args: argparse.Namespace) -> int:
    extra = args.args[1:] if args.args[:1] == ["--"] else args.args
    cmd = cargo_command("run", "--release", "--quiet") + ["--", *extra]
    return subprocess.run(cmd).returncode


def do_ota(ui: UI, args: argparse.Namespace) -> int:
    options = options_from_args(args)
    package = Path(args.package).resolve() if args.package else None
    if package is None:
        build_dir = options.build_dir if args.no_build else do_build(ui, options)
        package = require_artifact(build_dir, PACKAGE)
    target = "swd" if args.swd else f"usb:{args.port}" if args.port else "auto"
    run(ui, cargo_command("run", "--release", "--quiet") + ["--", "-t", target, "ota", str(package)] +
        ([f"--{args.part}"] if args.part else []))
    return 0


# ----------------------------------------------------------------------- rest

def do_package(ui: UI, args: argparse.Namespace) -> int:
    build_dir = REPO_ROOT / "build" / ("Release" if args.release else "Debug")
    if not (build_dir / "CMakeCache.txt").is_file():
        raise FriendlyError(f"{build_dir} is not configured. Run ./build.py build first.")
    run(ui, ["cmake", "--build", build_dir, "--target", "tc-package"], env=toolchain_env())
    summarize(ui, build_dir)
    return 0


def do_test(ui: UI, args: argparse.Namespace) -> int:
    run(ui, [sys.executable, "-m", "unittest", "discover", "-s", REPO_ROOT / "tests"])
    if args.no_ui:
        return 0
    env = dict(os.environ)
    package = REPO_ROOT / "build" / "Debug" / PACKAGE
    if package.is_file():
        env["TC_TEST_PACKAGE"] = str(package)
    run(ui, cargo_command("test"), env=env)
    return 0


def do_clean(ui: UI, args: argparse.Namespace) -> int:
    target = REPO_ROOT / "build"
    if target.is_symlink():
        raise FriendlyError(f"{target} is a symbolic link; remove it yourself")
    if target.is_dir():
        shutil.rmtree(target)
    ui.say("ok", f"{target} removed")
    return 0


# ------------------------------------------------------------------ arguments

def probe_flags(sp) -> None:
    sp.add_argument("--dry-run", action="store_true", help="print the ST-Link commands, write nothing")
    sp.add_argument("--stm32prog-cli", metavar="PATH")
    sp.add_argument("--stm32prog-connect", default=stlink.DEFAULT_CONNECT, metavar="ARGS",
                    help=f"default: {stlink.DEFAULT_CONNECT!r}; add sn=<serial> with several probes")


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--trace", action="store_true", help="show Python tracebacks")
    parser.add_argument("--emoji", choices=("auto", "on", "off"), default="auto")
    parser.add_argument("--toolchain", help="CMake toolchain file (default cmake/gcc-arm-none-eabi.cmake)")
    parser.add_argument("--generator", default="Ninja", help="CMake generator")
    commands = parser.add_subparsers(dest="command", required=True)

    def mode(sp) -> None:
        group = sp.add_mutually_exclusive_group()
        group.add_argument("--debug", action="store_true", help="Debug build (default)")
        group.add_argument("--release", action="store_true", help="Release build: optimised, signed")

    def build_flags(sp) -> None:
        mode(sp)
        sp.add_argument("--app-version", metavar="M.m.p")
        sp.add_argument("--bootloader-version", type=lambda text: int(text, 0), metavar="N")
        signing = sp.add_mutually_exclusive_group()
        signing.add_argument("--sign", dest="sign", action="store_true", default=None,
                             help="signing bootloader, signed images (default for --release)")
        signing.add_argument("--no-sign", dest="sign", action="store_false",
                             help="bootloader that runs unsigned images: bench only (default for --debug)")
        sp.add_argument("--signing-key", metavar="FILE", help=".lckey that signs (default: the SEDS team key)")
        sp.add_argument("--public-key", metavar="FILE", action="append", help=".pub the bootloader trusts; repeatable")
        sp.add_argument("--launchcore", type=launchcore_choice, metavar="DIR",
                        help="build with this LaunchCore checkout instead of the pinned release ('pinned', the default)")
        sp.add_argument("--no-watchdog", action="store_true", help="leave the 4 s watchdog off (debugging)")
        sp.add_argument("--test-crash-after-ms", type=int, default=0, metavar="MS",
                        help="rollback test: an image that crashes after MS (1000..4999)")

    sp = commands.add_parser("build", help="bootloader, both slots, factory image and update package")
    build_flags(sp)
    sp.set_defaults(func=lambda ui, args: do_build(ui, options_from_args(args)) and 0)

    sp = commands.add_parser("flash", help="build, then write over SWD (ST-Link on J5)")
    build_flags(sp)
    probe_flags(sp)
    sp.add_argument("--stage", choices=("all", "bootloader", "app"), default="all")
    sp.add_argument("--no-build", action="store_true", help="flash what is already built")
    persist = sp.add_mutually_exclusive_group()
    persist.add_argument("--erase-persist", action="store_true", help="also erase the settings and calibration")
    persist.add_argument("--keep-persist", action="store_true", help="keep them (default)")
    sp.set_defaults(func=do_flash)

    # The hardware test's options come from SparkCore (hwtest_parser), so they are
    # parsed only when it runs: everything after "hwtest" goes to it.
    sp = commands.add_parser("hwtest", add_help=False,
                             help="test the board itself, before the main firmware (./build.py hwtest -h)")
    sp.set_defaults(func=do_hwtest)

    sp = commands.add_parser("ui", help="desktop UI; arguments after -- go to tc-ui")
    sp.add_argument("args", nargs=argparse.REMAINDER)
    sp.set_defaults(func=do_ui)

    sp = commands.add_parser("ota", help="update through the running firmware, over USB or SWD")
    build_flags(sp)
    way = sp.add_mutually_exclusive_group()
    way.add_argument("--port", help="USB port (default: found automatically, else the ST-Link)")
    way.add_argument("--swd", action="store_true", help="through the ST-Link")
    sp.add_argument("--no-build", action="store_true")
    sp.add_argument("--package", metavar="FILE", help="send this .seds instead of building")
    # Without one of these the board gets what it needs: the bootloader only if it is newer.
    part = sp.add_mutually_exclusive_group()
    part.add_argument("--application", dest="part", action="store_const", const="application",
                      help="install only the application")
    part.add_argument("--bootloader", dest="part", action="store_const", const="bootloader",
                      help="install only the bootloader; it must be newer (--bootloader-version)")
    part.add_argument("--combined", dest="part", action="store_const", const="combined",
                      help="install both, with one restart: what happens anyway when the package has a newer bootloader")
    sp.set_defaults(func=do_ota)

    sp = commands.add_parser("package", help="make the factory image and the .seds again")
    mode(sp)
    sp.set_defaults(func=do_package)

    sp = commands.add_parser("test", help="all tests that need no board")
    sp.add_argument("--no-ui", action="store_true", help="skip the Rust client")
    sp.set_defaults(func=do_test)

    sp = commands.add_parser("clean", help="remove build/")
    sp.set_defaults(func=do_clean)
    return parser


def parse_args(argv: Optional[list[str]] = None) -> argparse.Namespace:
    """Everything after "hwtest" is the hardware test's (hwtest_parser)."""
    parser = make_parser()
    args, rest = parser.parse_known_args(argv)
    if rest and args.command != "hwtest":
        parser.error(f"unrecognized arguments: {' '.join(rest)}")
    args.hwtest_argv = rest
    return args


def main(argv: Optional[list[str]] = None) -> int:
    args = parse_args(argv)
    ui = UI(args.emoji)
    try:
        return args.func(ui, args) or 0
    except FriendlyError as error:
        if args.trace:
            raise
        ui.say("err", str(error))
        return 2
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
