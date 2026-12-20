import unittest

from native_build import build, run


class Units(unittest.TestCase):
    def test_pure_functions(self):
        run(build("units_harness", "Common/Src/sensor_math.c", "Common/Src/tc_tables.c", "App/Src/boot_confirm.c"))

    def test_chip_temperature(self):
        # The U535 sensor conversion shared by the bootloader's thermal hooks and the application.
        self.assertEqual(run(build("thermal_harness", "Common/Src/thermal_u5.c", defines=("THERMAL_U5_HOST_TEST",))),
                         "ok\n")


if __name__ == "__main__":
    unittest.main()
