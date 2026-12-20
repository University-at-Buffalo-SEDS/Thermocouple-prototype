"""The firmware's SWD rings (the application's link; the hardware test uses SparkCore's)."""
import unittest

from native_build import build, run


def link(*commands):
    return run(build("swd_harness", "Common/Src/swd_link.c"), "\n".join(("init",) + commands) + "\n").splitlines()


class Rings(unittest.TestCase):
    def test_host_attach_and_timeout(self):
        self.assertEqual(link("poll 10", "attached", "up 10", "beat 7", "poll 20", "attached", "up 10",
                              "poll 2021", "attached", "up 10"), ["0", "0", "1", "1", "0", "0"])

    def test_frames_are_all_or_nothing(self):
        self.assertEqual(link("beat 1", "poll 1", "up 4000", "up 200", "up 95", "up 1"), ["1", "0", "1", "0"])

    def test_host_to_board_wraps(self):
        text = ["".join(chr(97 + (i + n) % 26) for i in range(700)) for n in range(5)]
        self.assertEqual(link(*(f"down {t}" for t in text)), text)


if __name__ == "__main__":
    unittest.main()
