"""Updates on the board's side: App/Src/ota.c with the pinned LaunchCore, on a simulated flash with
the board's two bootloader copies."""
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from native_build import ROOT, build, run

FLASH, SLOT_B, BOOTLOADER_RAM = 0x08000000, 0x08040000, 0x20004000
BEGIN, CHUNK, FINISH, ABORT, STATUS = range(1, 6)
OK, BAD_STATE, NO_SPACE, BAD_IMAGE, WRONG_SLOT, NOT_NEWER = 0, 2, 4, 6, 8, 9
APPLICATION, BOOTLOADER = 0, 1


def launchcore():
    tag = re.search(r"\b([0-9a-f]{40})\b", (ROOT / "cmake/launchcore_fetch.cmake").read_text())[1]
    path = ROOT / ".deps" / f"launchcore-{tag}"
    if not path.is_dir():
        raise unittest.SkipTest("LaunchCore is not fetched yet; ./build.py build does that")
    return path


def board(built_with, running):
    """The firmware built with one bootloader version, on a board that has another."""
    lc = launchcore().relative_to(ROOT)
    core = [f"{lc}/bootloader/src/{n}.c" for n in ("metadata", "storage", "image_validate", "bundle", "bootloader_update",
                                                   "bootloader_copies", "signing_policy", "crc32", "sha256")]
    update = [f"{lc}/update_lib/src/{n}.c" for n in ("update_begin", "update_write", "update_finish", "update_abort",
                                                     "bundle_update", "confirm_boot")]
    return build("ota_harness", "App/Src/ota.c", *core, *update,
                 includes=("tests/native/stub", f"{lc}/bootloader/include", f"{lc}/update_lib/include"),
                 defines=('LAUNCHCORE_CONFIG_FILE="board_launchcore_config.h"', "LAUNCHCORE_SIGNING=0",
                          f"LAUNCHCORE_BOOTLOADER_VERSION={built_with}u", f"RUNNING_BOOTLOADER={running}u",
                          "LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST=tc_handoff"))


class Updates(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(prefix="tc-ota-")
        cls.addClassCleanup(cls.dir.cleanup)
        d, tools = Path(cls.dir.name), launchcore() / "tools"
        payload = struct.pack("<II", 0x20040000, SLOT_B + 0x501) + bytes(range(256)) * 12
        (d / "in.bin").write_bytes(payload)
        # A bootloader linked to run from RAM, as the first stage loads it.
        cls.loader = struct.pack("<II", 0x20040000, BOOTLOADER_RAM + 0x201) + bytes(range(256)) * 17 + b"end"
        (d / "boot.bin").write_bytes(cls.loader)

        def tool(name, *args):
            r = subprocess.run([sys.executable, str(tools / name), *map(str, args)], capture_output=True, text=True)
            if r.returncode:
                raise AssertionError(r.stderr)
        for name, base in (("a", 0x08008000), ("b", SLOT_B)):
            tool("mkimage.py", "--input", d / "in.bin", "--output", d / name, "--slot-base", hex(base),
                 "--vector-table", hex(base + 0x400), "--header-size", "0x400", "--version", "2.0.0", "--xip", "--no-sign")
        tool("mkbundle.py", "--no-sign", "--bootloader", d / "boot.bin", "--bootloader-version", "4", "--output", d / "v4")
        cls.files = {n: (d / n).read_bytes() for n in ("a", "b", "v4")}
        cls.flash = d / "flash"

    def send(self, data, kind, more=0, at=0):
        """Commands of one transfer."""
        out = [f"req {at} {(struct.pack('<BIB', BEGIN, len(data), kind)).hex()}"]
        out += [f"req {at} {(struct.pack('<BI', CHUNK, o) + data[o:o + 512]).hex()}" for o in range(0, len(data), 512)]
        return out + [f"req {at} {bytes((FINISH, more)).hex()}"]

    def play(self, commands, built_with=3, running=3):
        lines = run(board(built_with, running), "\n".join(commands) + "\n").splitlines()
        printing = ("req", "poll", "state", "boot", "refuse", "result", "marks", "confirm")
        self.assertEqual(len(lines), sum(c.split()[0] in printing for c in commands))
        return lines

    def statuses(self, lines):
        return [bytes.fromhex(line)[1] for line in lines if len(line) == 48]

    def test_application(self):
        out = self.play(["init", *self.send(self.files["b"], APPLICATION), "state", "poll 400", "poll 600"])
        self.assertEqual(set(self.statuses(out)), {OK})
        self.assertEqual(out[-3:], ["0 1 1", "0", "1"])

    def test_bootloader_goes_to_the_other_copy_and_starts_on_trial(self):
        # 4: an application built with the new bootloader, on a board with the old
        # one. LaunchCore 3.0.0 reported success here and did nothing.
        staged, requested = self.flash, Path(f"{self.flash}.requested")
        for built_with in (3, 4):
            out = self.play(["init", *self.send(self.files["v4"], BOOTLOADER), "state", "poll 600", "marks",
                             f"save {staged}"], built_with)
            self.assertEqual(set(self.statuses(out)), {OK})
            # Staged in copy B, copy A (running, confirmed) untouched.
            self.assertEqual(out[-3:], ["1 255 1", "1", "0 1 0 0"])
            # The old bootloader checks it, marks copy B TRIED and has the first stage start it once.
            self.assertEqual(self.play([f"load {staged}", "start 0 0", "boot", "marks", "state", f"save {requested}"]),
                             ["reset 1", "0 1 1 0", "1 255 0"])
            # One with a wrong signature is dropped, and the application starts.
            self.assertEqual(self.play([f"load {staged}", "start 0 0", "refuse", "state", "result"]),
                             ["1", "0 255 0", "2 4 7"])
        # The new one on its trial finds its own version and goes on with the
        # application, whose confirmation keeps it.
        self.assertEqual(self.play([f"load {requested}", "start 1 1", "boot", "result", "confirm", "marks", "result"],
                                   4, 4), ["1", "2 2 0", "0", "0 1 1 1", "2 3 0"])
        # A trial that ends in a reset goes back to copy A, which records the failure.
        self.assertEqual(self.play([f"load {requested}", "start 0 0", "boot", "result", "marks"]),
                         ["1", "2 4 9", "0 1 1 0"])

    def test_both_in_one_restart(self):
        out = self.play(["init", *self.send(self.files["b"], APPLICATION, more=1), "state", "poll 1000",
                         *self.send(self.files["v4"], BOOTLOADER, at=1000), "state", "poll 1600", f"save {self.flash}"])
        self.assertEqual(set(self.statuses(out)), {OK})
        self.assertIn("0 1 1", out)  # installed, waiting
        self.assertEqual(out[-2:], ["1 1 1", "1"])
        self.assertEqual(out.count("1"), 1)
        self.assertEqual(self.play([f"load {self.flash}", "start 0 0", "boot"]), ["reset 1"])
        # The new bootloader on trial still has the application to try.
        self.assertEqual(self.play([f"load {self.flash}", "start 1 1", "boot", "state"], 4, 4), ["1", "0 1 0"])

    def test_application_starts_if_the_bootloader_does_not_come(self):
        first = ["init", *self.send(self.files["b"], APPLICATION, more=1)]
        self.assertEqual(self.play([*first, "poll 29000", "poll 30001", "poll 30600"])[-3:], ["0", "0", "1"])
        self.assertEqual(self.play([*first, f"req 5 {bytes((ABORT,)).hex()}", "poll 600"])[-1], "1")

    def test_refusals(self):
        v4, b = self.files["v4"], self.files["b"]
        first = lambda data, kind: self.send(data, kind)[:2]  # noqa: E731
        self.assertEqual(self.statuses(self.play(["init", *first(v4, BOOTLOADER)], 3, 4)), [OK, NOT_NEWER])
        self.assertEqual(self.statuses(self.play(["init", *first(v4, BOOTLOADER)], 3, 0)), [OK, BAD_STATE])
        self.assertEqual(self.statuses(self.play(["init", *first(self.files["a"], APPLICATION)])), [OK, WRONG_SLOT])
        self.assertEqual(self.statuses(self.play(["init", *first(b, BOOTLOADER)])), [OK, BAD_IMAGE])
        self.assertEqual(self.statuses(self.play(["init", *first(v4, APPLICATION)])), [OK, BAD_IMAGE])
        for kind in (APPLICATION, BOOTLOADER):  # on trial nothing may be replaced
            self.assertEqual(self.statuses(self.play(["trial", *first(b, kind)]))[0], BAD_STATE)
            # A copy holds its bundle header, the bootloader and two marks.
            begin = struct.pack("<BIB", BEGIN, (0x30000, 0x8000 - 64)[kind] + 1, kind).hex()
            self.assertEqual(self.statuses(self.play(["init", f"req 0 {begin}"])), [NO_SPACE])

    def test_no_bootloader_while_the_running_copy_is_unconfirmed(self):
        # Its trial is not over (the other copy is the way back), or no first
        # stage started it (nothing would start the new one).
        for start in ("fresh", "single"):
            self.assertEqual(self.statuses(self.play([start, *self.send(self.files["v4"], BOOTLOADER)[:1]])),
                             [BAD_STATE], start)
        self.assertEqual(self.statuses(self.play(["fresh", *self.send(self.files["b"], APPLICATION)[:2]])), [OK, OK])

    def test_damage_is_found_before_anything_is_requested(self):
        bad = bytearray(self.files["v4"])
        bad[-1] ^= 1
        out = self.play(["init", *self.send(bytes(bad), BOOTLOADER), "state", "poll 600"])
        self.assertEqual(self.statuses(out)[-1], BAD_IMAGE)
        self.assertEqual(out[-2:], ["0 255 0", "0"])


class RunsFromRam(unittest.TestCase):
    def test_bootloader_is_linked_for_ram_and_fits_a_copy(self):
        """The first stage loads the bootloader to RAM and starts it there: every
        loaded section is in RAM, the vectors at LAUNCHCORE_BOOTLOADER_RAM_BASE."""
        elf = ROOT / "build/Debug/Thermocouple-PrototypeBootloader.elf"
        if not elf.is_file():
            self.skipTest("no build")
        sys.path.insert(0, str(ROOT))
        import build as script
        try:
            env = script.toolchain_env()
        except script.FriendlyError as error:
            self.skipTest(str(error))
        headers = subprocess.run(["arm-none-eabi-objdump", "-h", str(elf)], capture_output=True, text=True,
                                 env=env, check=True).stdout
        sections = {m[0]: (int(m[1], 16), int(m[2], 16)) for m in
                    re.findall(r"^\s*\d+\s+(\S+)\s+([0-9a-f]{8})\s+([0-9a-f]{8})\s", headers, re.M)}
        self.assertEqual(sections[".isr_vector"][1], BOOTLOADER_RAM)
        for name, (size, address) in sections.items():
            if size and name.startswith((".isr", ".text", ".rodata", ".data", ".bss", "._user")):
                self.assertEqual(address >> 24, 0x20, name)
        image = (ROOT / "build/Debug/Thermocouple-PrototypeBootloader.bin").stat().st_size
        self.assertLessEqual(image, 0x8000 - 320)


if __name__ == "__main__":
    unittest.main()
