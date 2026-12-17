import unittest

from native_build import build, run


class Units(unittest.TestCase):
    def test_pure_functions(self):
        run(build("units_harness", "Common/Src/sensor_math.c", "Common/Src/tc_tables.c", "App/Src/boot_confirm.c",
                  "HwTest/Src/hwt_pure.c"))


if __name__ == "__main__":
    unittest.main()
