"""Things that must agree across files, and what CubeMX may and may not change."""
import re
import subprocess
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from unittest import mock

from native_build import ROOT

sys.path[:0] = [str(ROOT), str(ROOT / "tools")]
import build  # noqa: E402
import hwtest  # noqa: E402
import stlink  # noqa: E402


def text(path):
    return (ROOT / path).read_text(encoding="utf-8")


def ioc():
    return dict(line.split("=", 1) for line in text("Thermocouple-Prototype.ioc").splitlines() if "=" in line)


class CubeMx(unittest.TestCase):
    """Only what the firmware relies on; everything else in the .ioc is free to change."""

    def test_hooks_are_in_main_c(self):
        result = subprocess.run([sys.executable, str(ROOT / "tools/apply_user_code.py"), "--check"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_pins_the_board_dictates(self):
        s = ioc()
        for pin, signal in {"PA5": "SPI1_SCK", "PA6": "SPI1_MISO", "PA7": "SPI1_MOSI", "PB0": "GPIO_Output",
                            "PA11": "USB_DM", "PA12": "USB_DP"}.items():
            self.assertTrue(s[f"{pin}.Signal"].endswith(signal), (pin, s[f"{pin}.Signal"]))

    def test_can_receive_output_is_never_driven(self):
        # PB9 is wired to the transceiver's RXD, an output.
        self.assertEqual(ioc()["PB9.Signal"], "GPIO_Input")

    def test_swd_stays_enabled(self):
        s = ioc()
        for pin in ("PA13 (JTMS/SWDIO)", "PA14 (JTCK/SWCLK)"):
            key = next(k for k in s if k.startswith(pin.split()[0]) and k.endswith(".Signal"))
            self.assertIn("SW", s[key])

    def test_generation_keeps_our_code(self):
        s = ioc()
        self.assertEqual(s["ProjectManager.KeepUserCode"], "true")
        self.assertIn("CMake", s["ProjectManager.TargetToolchain"])

    def test_generated_calls(self):
        main = text("Core/Src/main.c")
        for call in ("MX_GPIO_Init();", "MX_SPI1_Init();", "MX_ADC1_Init();", "MX_HASH_Init();"):
            self.assertRegex(main, rf"(?m)^  {re.escape(call)}")
        # The firmware starts these two itself, when it is ready for them.
        for call in ("MX_IWDG_Init();", "MX_USB_DRD_FS_PCD_Init();"):
            self.assertNotRegex(main, rf"(?m)^  {re.escape(call)}")


class Layout(unittest.TestCase):
    def test_regions_do_not_overlap(self):
        l = build.load_layout()
        order = [l.flash_base, l.slot_a, l.slot_b, l.metadata0, l.metadata1, l.persist, l.persist + l.persist_size]
        self.assertEqual(order, sorted(order))
        self.assertEqual(order[-1], 0x08080000)
        self.assertTrue(all(a % 0x2000 == 0 for a in order))
        # Slot B begins bank 2, so writing it never stalls code in slot A.
        self.assertEqual(l.slot_b, 0x08040000)

    def test_rust_client_agrees(self):
        header = text("Bootloader/board_config.h")
        rust = {m[0]: int(m[1].replace("_", ""), 16)
                for m in re.findall(r"const (\w+): u32 = (0x[0-9A-F_]+);", text("ui/src/swd.rs"))}
        for ours, theirs in {"RAM_BOOT_INFO": "BOARD_RAM_BOOT_INFO", "RAM_CRASH": "BOARD_RAM_CRASH",
                             "RAM_SWD_LINK": "BOARD_RAM_SWD_LINK", "SLOT_A_BASE": "BOARD_SLOT_A_BASE",
                             "SLOT_B_BASE": "BOARD_SLOT_B_BASE", "METADATA0_BASE": "BOARD_METADATA0_BASE",
                             "METADATA1_BASE": "BOARD_METADATA1_BASE"}.items():
            value = re.search(rf"#define\s+{theirs}\s+(0x[0-9A-Fa-f]+)", header)
            self.assertEqual(rust[ours], int(value[1], 16), ours)


class HwTestList(unittest.TestCase):
    def test_same_names_everywhere(self):
        cmake = re.search(r"set\(TC_HWTEST_NAMES ([^)]*)\)", text("HwTest/CMakeLists.txt"))[1].split()
        firmware = re.findall(r'(?m)^    \{"(\w+)", ', text("HwTest/Src/main.c"))
        documented = re.findall(r"(?m)^### `(\w+)`", text("docs/hardware-tests.md"))
        for other in (cmake, firmware, documented):
            self.assertEqual(list(hwtest.NAMES), other)

    def test_all_excludes_what_needs_wiring(self):
        self.assertNotIn("usb", hwtest.select([], True))
        self.assertEqual(hwtest.select(["usb", "mcu"], False), ["mcu", "usb"])


class BuildScript(unittest.TestCase):
    def options(self, *argv):
        return build.options_from_args(build.make_parser().parse_args(["build", *argv]))

    def test_signing_defaults(self):
        self.assertFalse(self.options().signing)
        self.assertTrue(self.options("--release").signing)
        self.assertTrue(self.options("--sign").signing)
        self.assertFalse(self.options("--release", "--no-sign").signing)

    def test_bad_values(self):
        for argv in (["--app-version", "1.2"], ["--app-version", "1.2.300"], ["--bootloader-version", "2"],
                     ["--test-crash-after-ms", "5000"], ["--signing-key", "/nonexistent"]):
            with self.assertRaises(build.FriendlyError, msg=argv):
                self.options(*argv)

    def test_crash_window_matches_firmware(self):
        limit = int(re.search(r"BOOT_CONFIRM_LINK_MIN_MS (\d+)u", text("App/Inc/boot_confirm.h"))[1])
        self.assertEqual(build.TEST_CRASH_MAX_MS, limit - 1)

    def test_flash_files(self):
        layout = build.load_layout()
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / build.FACTORY).write_bytes(bytes(range(256)) * 1984)
            files = build.flash_files("app", True, d, layout, d)
            self.assertEqual([a for _, a in files], [layout.slot_a, layout.persist])
            self.assertEqual(len(files[0][0].read_bytes()), layout.persist - layout.slot_a)
            self.assertEqual(files[1][0].read_bytes(), b"\xff" * layout.persist_size)
            # Never touches the settings unless asked to.
            self.assertEqual(build.flash_files("all", False, d, layout, d), [(d / build.FACTORY, layout.flash_base)])

    def test_wrong_chip_is_not_flashed(self):
        for found in (0x483, None):
            with mock.patch.object(stlink, "probe_device_id", return_value=(found, "")):
                with self.assertRaises(build.FriendlyError):
                    build.check_chip("cli", stlink.DEFAULT_CONNECT)

    def test_parser_has_every_hardware_test(self):
        args = build.make_parser().parse_args(["hwtest", *(f"--{n}" for n in hwtest.NAMES)])
        self.assertIsInstance(args, Namespace)
        self.assertTrue(all(getattr(args, f"hwtest_{n}") for n in hwtest.NAMES))


if __name__ == "__main__":
    unittest.main()
