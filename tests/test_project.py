"""Things that must agree across files, and what CubeMX may and may not change."""
import io
import json
from contextlib import redirect_stdout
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
        regions = [(l.flash_base, l.first_stage_size, "first stage"), (l.slot_a, l.slot_a_size, "slot A"),
                   (l.copy_a, l.copy_size, "bootloader copy A"), (l.slot_b, l.slot_a_size, "slot B"),
                   (l.copy_b, l.copy_size, "bootloader copy B"), (l.metadata0, l.metadata_size, "metadata 0"),
                   (l.metadata1, l.metadata_size, "metadata 1"), (l.persist, l.persist_size, "settings")]
        for (base, size, name), (following, _, _) in zip(regions, regions[1:]):
            self.assertLessEqual(base + size, following, name)
        self.assertEqual(l.persist + l.persist_size, 0x08080000)
        self.assertTrue(all(base % 0x2000 == 0 and size % 0x2000 == 0 for base, size, _ in regions))
        # Slot B begins bank 2, so writing it never stalls code in slot A; one
        # bootloader copy in each bank.
        self.assertEqual(l.slot_b, 0x08040000)
        self.assertLess(l.copy_a, 0x08040000)
        self.assertGreaterEqual(l.copy_b, 0x08040000)

    def test_first_stage_numbers_agree(self):
        """The first stage is never updated: the numbers it is built with, the
        LaunchCore config and the RAM-linked bootloader must agree."""
        header = text("Bootloader/board_config.h")
        config = text("Bootloader/board_launchcore_config.h")
        value = lambda src, name: int(re.search(rf"#define\s+{name}\s+(0x[0-9A-Fa-f]+)u", src)[1], 16)  # noqa: E731
        self.assertEqual(value(config, "LAUNCHCORE_FIRST_STAGE_HANDOFF"), value(header, "BOARD_RAM_HANDOFF"))
        self.assertEqual(value(config, "LAUNCHCORE_BOOTLOADER_RAM_BASE"), value(header, "BOARD_RAM_BOOTLOADER"))
        ld = text("Bootloader/linker_bootloader_ram.ld")
        self.assertEqual(int(re.search(r"IMAGE \(rwx\) : ORIGIN = (0x[0-9A-Fa-f]+)", ld)[1], 16),
                         value(header, "BOARD_RAM_BOOTLOADER"))
        self.assertIn("LENGTH = 32K - 320", ld)
        self.assertEqual(value(header, "BOARD_BOOTLOADER_COPY_SIZE"), 32 * 1024)
        # The hand-off follows the 128-byte boot-info block and comes before the crash record.
        self.assertEqual(value(header, "BOARD_RAM_HANDOFF"), value(header, "BOARD_RAM_BOOT_INFO") + 0x80)
        self.assertLessEqual(value(header, "BOARD_RAM_HANDOFF") + 16, value(header, "BOARD_RAM_CRASH"))

    def test_flash_ecc_registers_match_cmsis(self):
        """The guarded-read registers the board gives LaunchCore against ST's register header:
        FLASH_ECCR, its ECCD and ECCC flags, and SYSF_ECC as the area no bootloader read touches."""
        config = text("Bootloader/board_launchcore_config.h")
        cmsis = text("Drivers/CMSIS/Device/ST/STM32U5xx/Include/stm32u535xx.h")
        pos = lambda name: int(re.search(rf"#define FLASH_ECCR_{name}_Pos\s+\((\d+)UL\)", cmsis)[1])  # noqa: E731
        self.assertEqual(int(re.search(r"#define LAUNCHCORE_FLASH_ECC_FOREIGN \(1u << (\d+)\)", config)[1]), pos("SYSF_ECC"))
        flags = int(re.search(r"#define LAUNCHCORE_FLASH_ECC_FLAGS (0x[0-9A-F]+)u", config)[1], 16)
        self.assertEqual(flags, (1 << pos("ECCD")) | (1 << pos("ECCC")))
        self.assertIn("__IO uint32_t ECCR;             /*!< FLASH ECC register,                             Address offset: 0x30 */", cmsis)
        self.assertEqual(int(re.search(r"#define LAUNCHCORE_FLASH_ECCR (0x[0-9A-F]+)u", config)[1], 16), 0x40022000 + 0x30)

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


def spark_board():
    """SparkCore's BoardTests for HwTest/board.json: --sparkcore's or $SPARKCORE_DIR's checkout, or the
    pinned one in .deps/ (./build.py hwtest fetches it). Tests that need it skip without it."""
    try:
        return hwtest.board(fetch=False)
    except LookupError as error:
        raise unittest.SkipTest(f"SparkCore not here ({error}); set SPARKCORE_DIR or run ./build.py hwtest") from None


MANIFEST = json.loads(text("HwTest/board.json"))
TEST_NAMES = [t["name"] for t in MANIFEST["tests"]]
HWTEST_SOURCES = ("HwTest/Src/port.c", "HwTest/Src/bench_port.c", "HwTest/Src/test_mcu.c", "HwTest/Src/test_analog.c",
                  "HwTest/Src/test_io.c", "Common/Src/board.c", "Common/Src/ads122s14.c", "Common/Src/usb_cdc.c",
                  "Common/Src/link_framing.c")


class HwTestList(unittest.TestCase):
    """HwTest/board.json (SparkCore's manifest) against the firmware and docs."""

    def test_every_test_has_its_function_and_doc(self):
        sources = "".join(text(f"HwTest/Src/{n}") for n in ("test_mcu.c", "test_analog.c", "test_io.c"))
        for name in TEST_NAMES:
            self.assertRegex(sources, rf"(?m)^void test_{name.replace('-', '_')}_run\(void\)", name)
        for name in (t["name"] for t in MANIFEST["tests"] if t.get("live")):
            self.assertRegex(sources, rf"(?m)^void test_{name}_live\(void\)", name)
        documented = re.findall(r"(?m)^### `(\w+)`", text("docs/hardware-tests.md"))
        self.assertEqual(TEST_NAMES, documented)

    def test_sparkcore_accepts_the_port(self):
        board = spark_board()
        self.assertEqual(board.names, TEST_NAMES)
        self.assertEqual(board.port_problems(), [])

    def test_all_excludes_what_needs_wiring(self):
        board = spark_board()
        parse = hwtest_parser_for(board)
        self.assertNotIn("usb", board.chosen(parse("--all"))[0])
        self.assertEqual(board.chosen(parse("--usb", "--mcu"))[0], ["mcu", "usb"])
        self.assertEqual(board.chosen(parse("--full"))[0], TEST_NAMES)

    def test_benchmarks_have_their_hooks(self):
        """Every benchmark the hardware allows: dma, adc and frame have hooks, crypto both units;
        storage is not applicable (no SD card)."""
        benches = [b["name"] for b in MANIFEST["benchmarks"]]
        self.assertEqual(benches, ["cpu", "memory", "crypto", "math", "irq", "dma", "adc", "frame"])
        port = text("HwTest/Src/bench_port.c")
        for hook in ("sha256_hw", "crc32_hw", "dma_copy", "adc_capture", "adc_max_rate_hz", "frame_encode",
                     "frame_decode", "irq_number"):
            self.assertRegex(port, rf"\.{hook} = ", hook)
        self.assertNotIn(".block_read", port)
        self.assertIn("storage", text("docs/hardware-tests.md"))
        self.assertIn("link_framing.c", text("HwTest/CMakeLists.txt"))
        self.assertNotIn("sparkcore_dir.txt", text("HwTest/CMakeLists.txt"))  # the shim finds SparkCore
        copy = port[port.index("static bool dma_copy"):port.index("/* ---", port.index("static bool dma_copy"))]
        self.assertIn("HAL_DMA_Abort(&s_dma)", copy)
        capture = port[port.index("static uint32_t adc_capture"):port.index("/* ---", port.index("static uint32_t adc_capture"))]
        self.assertIn("HAL_DMA_Abort(&dma)", capture)
        self.assertIn("HAL_DMA_DeInit(&dma)", capture)
        self.assertIn("LL_ADC_REG_CONV_SINGLE", capture)  # ADC1 back to CubeMX's mode

    def test_no_vrefbuf_and_no_option_byte_writes(self):
        """SparkCore's hard rules over every source the hardware test image compiles, also
        without SparkCore here (its own check, sparkcore.safety, runs below when it is)."""
        vrefbuf = re.compile(r"VREFBUF|0x4600740|0x5600740|RCC_APB3ENR_VREFEN", re.IGNORECASE)
        option = re.compile(r"OPTKEYR|OPTSTRT|OB_Unlock|OBProgram|OB_Launch|0x08192A3B|0x4C5D6E7F", re.IGNORECASE)
        for path in HWTEST_SOURCES:
            for n, line in enumerate(text(path).splitlines(), 1):
                self.assertNotRegex(line, vrefbuf, f"{path}:{n}")
                self.assertNotRegex(line, option, f"{path}:{n}")
        board = spark_board()
        sys.path.insert(0, str(board.sparkcore_dir / "host"))
        from sparkcore import safety
        self.assertEqual(safety.scan(*(ROOT / p for p in HWTEST_SOURCES), ROOT / "HwTest"), [])

    def test_spi_sweep_rises_to_the_manifest_maximum(self):
        bus = next(b for b in MANIFEST["buses"] if b["test"] == "adc")
        analog = text("HwTest/Src/test_analog.c")
        steps = [int(v.rstrip("u")) for v in re.search(r"k_spi_khz\[SPI_STEPS\] = \{([^}]*)\}", analog)[1].split(",")]
        self.assertEqual(steps, sorted(set(steps)))
        self.assertEqual(steps[-1], bus["max"])
        self.assertEqual(int(re.search(r"#define SPI_MAX_KHZ (\d+)u", analog)[1]), bus["max"])
        self.assertEqual(int(re.search(r"#define SPI_STEPS (\d+)u", analog)[1]), len(steps))
        # 48 MHz / 8 is what the application uses (Core/Src/spi.c).
        self.assertIn("SPI_BAUDRATEPRESCALER_8;", text("Core/Src/spi.c"))
        self.assertEqual(48000 // 8, bus["max"])

    def test_ram_places_agree_with_the_board(self):
        header = text("Bootloader/board_config.h")
        value = lambda name: int(re.search(rf"#define\s+{name}\s+(0x[0-9A-Fa-f]+)", header)[1], 16)
        self.assertEqual(int(MANIFEST["swd_link_base"], 16), value("BOARD_RAM_SWD_LINK"))
        script = text("HwTest/hwtest.ld")
        self.assertEqual(int(re.search(r"REPORT \(rw\)\s*: ORIGIN = (0x[0-9A-Fa-f]+)", script)[1], 16),
                         value("BOARD_RAM_HWTEST"))
        ram = int(re.search(r"RAM\s+\(rwx\)\s*: ORIGIN = (0x[0-9A-Fa-f]+)", script)[1], 16)
        self.assertEqual(ram, value("BOARD_RAM_FREE"))
        self.assertLessEqual(value("BOARD_RAM_SWD_LINK") + 0x2000, ram, "SparkCore reserves 8 KiB for the link")
        flash = int(re.search(r"FLASH\s+\(rx\)\s*: ORIGIN = 0x08000000, LENGTH = (\d+)K", script)[1]) * 1024
        self.assertLessEqual(0x08000000 + flash, value("BOARD_BOOTLOADER_COPY_A_BASE"))

    def test_the_tool_only_finds_sparkcore(self):
        """tools/hwtest.py is SparkCore's tools/board_hwtest.py.example: no runner, protocol or
        selection logic of its own."""
        tool = text("tools/hwtest.py")
        for name in ("def select", "def needs", "EXIT_", "def run_command"):
            self.assertNotIn(name, tool)
        self.assertRegex(text("cmake/sparkcore_fetch.cmake"), r"(?m)^set\(SPARKCORE_REF [0-9a-f]{40}\)")
        board = spark_board()
        example = board.sparkcore_dir / "tools" / "board_hwtest.py.example"
        self.assertEqual(tool, example.read_text(encoding="utf-8"))


class HelpWithoutSparkCore(unittest.TestCase):
    def test_short_list_from_board_json(self):
        out = io.StringIO()
        with mock.patch.object(build.hwtest, "find_sparkcore", side_effect=LookupError("none")), \
                mock.patch.object(build.hwtest, "board", side_effect=AssertionError("would fetch")), \
                redirect_stdout(out), self.assertRaises(SystemExit) as stop:
            build.do_hwtest(build.UI("off"), build.parse_args(["hwtest", "-h"]))
        self.assertEqual(stop.exception.code, 0)
        for name in TEST_NAMES:
            self.assertIn(f"--{name}", out.getvalue())
        self.assertIn("is not here yet", out.getvalue())


def hwtest_parser_for(board):
    parser = build.hwtest_parser(board)
    return lambda *argv: parser.parse_args(list(argv))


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

    def test_launchcore_choice(self):
        key = "-DFETCHCONTENT_SOURCE_DIR_SEDSLAUNCHCORE="
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "cmake").mkdir()
            (Path(d) / "cmake/launchcore_stm32.cmake").touch()
            chosen = build.configure_command(self.options("--launchcore", d))
            self.assertIn(key + str(Path(d).resolve()), chosen)
        for argv in ([], ["--launchcore", "pinned"]):  # nothing lingers from the build before
            self.assertIn(key, build.configure_command(self.options(*argv)))
        with mock.patch("sys.stderr"), self.assertRaises(SystemExit):
            self.options("--launchcore", "/nonexistent")

    def test_ota_parts(self):
        for flags, want in (([], []), (["--bootloader"], ["--bootloader"]), (["--combined"], ["--combined"]),
                            (["--application"], ["--application"])):
            with mock.patch.object(build, "run") as run, mock.patch("builtins.print"):
                self.assertEqual(build.main(["ota", "--swd", "--package", "x.seds", *flags]), 0)
            cmd = run.call_args[0][1]
            self.assertEqual(cmd[cmd.index("ota") + 2:], want)

    def test_crash_window_matches_firmware(self):
        limit = int(re.search(r"BOOT_CONFIRM_LINK_MIN_MS (\d+)u", text("App/Inc/boot_confirm.h"))[1])
        self.assertEqual(build.TEST_CRASH_MAX_MS, limit - 1)

    def test_flash_files(self):
        layout = build.load_layout()
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            factory = bytes(range(256)) * 1984  # 0x08000000 to the end of metadata 1
            (d / build.FACTORY).write_bytes(factory)
            cut = lambda base, size: factory[base - layout.flash_base:base - layout.flash_base + size]  # noqa: E731
            files = build.flash_files("app", True, d, layout, d)
            self.assertEqual([a for _, a in files], [layout.slot_a, layout.metadata0, layout.persist])
            self.assertEqual(files[0][0].read_bytes(), cut(layout.slot_a, layout.slot_a_size))
            self.assertEqual(files[1][0].read_bytes(), cut(layout.metadata0, 2 * layout.metadata_size))
            self.assertEqual(files[2][0].read_bytes(), b"\xff" * layout.persist_size)
            # The firmware alone leaves the first stage and both bootloader copies alone.
            for path, base in files[:2]:
                end = base + len(path.read_bytes())
                for other in (layout.flash_base, layout.copy_a, layout.copy_b):
                    self.assertFalse(base <= other < end, hex(other))
            files = build.flash_files("bootloader", False, d, layout, d)
            self.assertEqual([a for _, a in files], [layout.flash_base, layout.copy_a, layout.copy_b])
            self.assertEqual(files[1][0].read_bytes(), cut(layout.copy_a, layout.copy_size))
            # Never touches the settings unless asked to.
            self.assertEqual(build.flash_files("all", False, d, layout, d), [(d / build.FACTORY, layout.flash_base)])
            (d / build.FACTORY).write_bytes(factory[:0x40000])
            with self.assertRaises(build.FriendlyError):
                build.flash_files("bootloader", False, d, layout, d)

    def test_wrong_chip_is_not_flashed(self):
        for found in (0x483, None):
            with mock.patch.object(stlink, "probe_device_id", return_value=(found, "")):
                with self.assertRaises(build.FriendlyError):
                    build.check_chip("cli", stlink.DEFAULT_CONNECT)

    def test_parser_has_every_hardware_test(self):
        args = build.parse_args(["--emoji", "off", "hwtest", *(f"--{n}" for n in TEST_NAMES), "--bench", "cpu"])
        self.assertEqual((args.command, args.emoji), ("hwtest", "off"))
        self.assertEqual(args.hwtest_argv, [*(f"--{n}" for n in TEST_NAMES), "--bench", "cpu"])
        board = spark_board()
        h = build.hwtest_parser(board).parse_args(args.hwtest_argv)
        self.assertIsInstance(h, Namespace)
        self.assertEqual(board.chosen(h), (TEST_NAMES, ["cpu"]))
        with self.assertRaises(SystemExit), mock.patch("sys.stderr"):
            build.parse_args(["build", "--all"])  # only hwtest takes options it does not know

    def test_hwtest_dry_run(self):
        """The ST-Link and host tool commands, without hardware: SparkCore's run command."""
        board = spark_board()
        args = build.parse_args(["hwtest", "--mcu", "--bench", "cpu", "--dry-run", "--stm32prog-cli", "cli",
                                 "--sparkcore", str(board.sparkcore_dir)])
        with mock.patch.object(build, "run"), mock.patch.object(build, "require_artifact",
                                                                return_value=ROOT / "build/HwTest/TC-HwTest.bin"), \
                mock.patch.object(build, "require_cli", return_value="cli"), \
                mock.patch("builtins.print") as printed:
            self.assertEqual(build.do_hwtest(build.UI("off"), args), 0)
        lines = [call.args[0] for call in printed.call_args_list]
        self.assertIn("sparkcore.py run --board", lines[-1])
        self.assertIn("mcu --runs", lines[-1])
        self.assertIn("--bench cpu", lines[-1])


if __name__ == "__main__":
    unittest.main()
