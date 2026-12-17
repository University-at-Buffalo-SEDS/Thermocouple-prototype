"""Wire format: the firmware's bytes equal tests/golden, which the Rust client tests against too."""
import sys
import unittest
from pathlib import Path

from native_build import build, run

GOLDEN = Path(__file__).parent / "golden"


def frames():
    binary = build("protocol_harness", "Common/Src/protocol.c", "Common/Src/link_framing.c", "Common/Src/tc_config.c")
    return dict(line.split() for line in run(binary).splitlines())


class Protocol(unittest.TestCase):
    def test_golden(self):
        for name, data in frames().items():
            self.assertEqual((GOLDEN / f"{name}.hex").read_text().strip(), data, name)


if __name__ == "__main__":
    if "--update" in sys.argv:  # after a deliberate change of the format
        for name, data in frames().items():
            (GOLDEN / f"{name}.hex").write_text(data + "\n")
    else:
        unittest.main()
