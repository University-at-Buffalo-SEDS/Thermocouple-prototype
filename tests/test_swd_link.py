"""The firmware's SWD rings, and the Python reader of the log (tools/hwtest.py) on them."""
import sys
import unittest

from native_build import ROOT, build, run

sys.path.insert(0, str(ROOT / "tools"))
import hwtest  # noqa: E402


def link(*commands):
    return run(build("swd_harness", "Common/Src/swd_link.c"), "\n".join(("init",) + commands) + "\n").splitlines()


def snapshots(*commands):
    return [bytes.fromhex(line) for line in link(*commands)]


class Rings(unittest.TestCase):
    def test_host_attach_and_timeout(self):
        self.assertEqual(link("poll 10", "attached", "up 10", "beat 7", "poll 20", "attached", "up 10",
                              "poll 2021", "attached", "up 10"), ["0", "0", "1", "1", "0", "0"])

    def test_frames_are_all_or_nothing(self):
        self.assertEqual(link("beat 1", "poll 1", "up 4000", "up 200", "up 95", "up 1"), ["1", "0", "1", "0"])

    def test_host_to_board_wraps(self):
        text = ["".join(chr(97 + (i + n) % 26) for i in range(700)) for n in range(5)]
        self.assertEqual(link(*(f"down {t}" for t in text)), text)


class LogReader(unittest.TestCase):
    def read(self, *commands):
        reader = hwtest.LogReader()
        return [reader.feed(s) for s in snapshots(*commands)]

    def test_increments(self):
        self.assertEqual(self.read("log one", "snap", "snap", "log two", "snap"), ["one\r\n", "", "two\r\n"])

    def test_across_the_end_of_the_ring(self):
        out = self.read("fill 2000 a", "snap", "fill 2000 b", "snap", "fill 2000 c", "snap", "fill 2000 d", "snap")
        self.assertEqual(out, [c * 2000 for c in "abcd"])

    def test_first_look_after_a_wrap_gets_the_newest_text(self):
        out = self.read("fill 2000 a", "fill 2000 b", "fill 2000 c", "log end", "snap")[0]
        self.assertIn("text lost", out)
        self.assertTrue(out.endswith("c" * 2000 + "end\r\n"))

    def test_lost_text_is_marked(self):
        # The write position alone would look like 1904 new bytes here.
        out = self.read("fill 100 a", "snap", "fill 2000 b", "fill 2000 c", "fill 2000 d", "snap")[1]
        self.assertIn("text lost", out)
        self.assertTrue(out.endswith("c" * 2000 + "d" * 2000))

    def test_restart_and_no_firmware(self):
        reader = hwtest.LogReader()
        first, = snapshots("fill 500 x", "snap")
        again, = snapshots("log start", "snap")
        self.assertEqual(reader.feed(b"\0" * hwtest.READ_SIZE), "")
        self.assertEqual(len(reader.feed(first)), 500)
        self.assertEqual(reader.feed(b""), "")
        self.assertEqual(reader.feed(again), "start\r\n")

    def test_monitor(self):
        snaps = iter(snapshots("log HWTEST RESULT: FAIL (old)", "snap", "log HWTEST START: 1 test(s): adc", "snap",
                               "log HWTEST RESULT: PASS (1 passed, 0 failed, 0 skipped)", "snap"))
        lines = []
        self.assertEqual(hwtest.monitor(lambda: next(snaps), 10, echo=lines.append), "PASS")
        self.assertEqual(len(lines), 2)
        ticks = iter(range(100))
        self.assertIsNone(hwtest.monitor(lambda: b"", 5, clock=lambda: next(ticks)))


if __name__ == "__main__":
    unittest.main()
