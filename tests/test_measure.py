"""Measurement cycle against a simulated ADC on a model of the board."""
import json
import unittest

from native_build import build, run

TC, RTD, NTC = 0, 1, 2
K, T = 3, 7
ADC, OPEN, SHORT, RANGE, CJ, SUPPLY, ADC_RESET = (1 << i for i in range(7))


def sim(script):
    binary = build("measure_harness", "Common/Src/measure.c", "Common/Src/ads122s14.c", "Common/Src/sensor_math.c",
                   "Common/Src/tc_tables.c", "Common/Src/tc_config.c", "Common/Src/link_framing.c")
    return [json.loads(line) for line in run(binary, "\n".join(script.split(";")) + "\n").splitlines()]


class Thermocouple(unittest.TestCase):
    def test_type_k(self):
        for t in (-100, 0, 25, 400, 1200):
            s = sim(f"ohms 10;tc_at {t};run 2")[-1]
            self.assertEqual(s["faults"], 0)
            self.assertAlmostEqual(s["temp"], t, delta=0.05)
            self.assertAlmostEqual(s["ohms"], 10, delta=0.5)

    def test_cold_junction_is_compensated(self):
        s = sim("die 47;ohms 10;tc_at 300;run 2")[-1]
        self.assertAlmostEqual(s["cj"], 47, delta=0.05)
        self.assertAlmostEqual(s["temp"], 300, delta=0.05)

    def test_bias_current_in_a_long_cable_is_removed(self):
        # 0.825 uA in 300 ohm are 250 uV: 6 degC on type K without the correction.
        s = sim("ohms 300;tc_at 100;run 2")[-1]
        self.assertAlmostEqual(s["temp"], 100, delta=0.1)

    def test_open(self):
        s = sim("run 2")[-1]
        self.assertEqual(s["faults"], OPEN)
        self.assertIsNone(s["temp"])

    def test_disconnect_and_reconnect(self):
        out = sim("ohms 10;tc_at 100;run 3;ohms inf;run 4;ohms 10;run 4")
        self.assertEqual(out[2]["faults"], 0)
        self.assertTrue(all(s["temp"] is None for s in out[4:7]), out[4:7])
        self.assertEqual(out[6]["faults"], OPEN)
        self.assertAlmostEqual(out[-1]["temp"], 100, delta=0.1)

    def test_backup_inputs(self):
        s = sim("backup 1;apply 0;ohms 10;tc_at 250;run 2")[-1]
        self.assertAlmostEqual(s["temp"], 250, delta=0.05)

    def test_board_rtd_needs_the_rework(self):
        s = sim("cj_source 1;apply 0;ohms 10;tc_at 200;run 2")[-1]
        self.assertEqual((s["faults"], s["cj_source"]), (CJ, 0))
        self.assertAlmostEqual(s["temp"], 200, delta=0.05)  # fell back to the die sensor
        # 109.73 ohm is 25 degC.
        s = sim("cj_source 1;apply 0;r6 109.735;r6_return 1;ohms 10;tc_at 200;run 2")[-1]
        self.assertEqual((s["faults"], s["cj_source"]), (0, 1))
        self.assertAlmostEqual(s["cj"], 25, delta=0.2)

    def test_fixed_cold_junction(self):
        s = sim("cj_source 2;cj_fixed 25;apply 0;ohms 10;tc_at 200;run 2")[-1]
        self.assertEqual((s["faults"], s["cj_source"], s["cj"]), (0, 2, 25))


class Resistance(unittest.TestCase):
    def test_pt100(self):
        for ohms, t in ((22.825, -190), (100, 0), (138.506, 100), (390.481, 850)):
            s = sim(f"sensor 1;apply 0;ohms {ohms};run 1")[-1]
            self.assertEqual(s["range"], 0)
            self.assertAlmostEqual(s["ohms"], ohms, delta=0.02)
            self.assertAlmostEqual(s["temp"], t, delta=0.1)

    def test_pt1000(self):
        s = sim("sensor 1;rtd_r0 1000;apply 0;ohms 1385.06;run 2")[-1]
        self.assertAlmostEqual(s["temp"], 100, delta=0.1)

    def test_thermistor_ranges(self):
        for ohms in (50, 900, 3000, 10000, 70000, 100000, 400000, 1.0e6):
            s = sim(f"sensor 2;apply 0;ohms {ohms};run 2")[-1]
            self.assertEqual(s["faults"] & (OPEN | SHORT), 0, (ohms, s))
            self.assertAlmostEqual(s["ohms"] / ohms, 1, delta=0.003)
        s = sim("sensor 2;apply 0;ohms 10000;run 2")[-1]
        self.assertAlmostEqual(s["temp"], 25, delta=0.05)

    def test_open_short_and_back(self):
        out = sim("sensor 2;apply 0;run 2;ohms 10000;run 3;ohms 0.2;run 4;ohms inf;run 2")
        self.assertEqual(out[1]["faults"], OPEN)
        self.assertAlmostEqual(out[4]["temp"], 25, delta=0.1)
        self.assertEqual(out[8]["faults"], SHORT)
        self.assertEqual(out[-1]["faults"], OPEN)

    def test_backup_inputs(self):
        s = sim("sensor 1;backup 1;apply 0;ohms 138.506;run 1")[-1]
        self.assertAlmostEqual(s["temp"], 100, delta=0.1)

    def test_current_trim(self):
        out = sim("sensor 1;apply 0;idac_error 1.02;ohms 100;run 1;trim_for 100")
        self.assertAlmostEqual(out[0]["ohms"], 102, delta=0.05)
        self.assertAlmostEqual(out[1]["trim"], 1.02, delta=0.0002)
        s = sim("sensor 1;trim 1.02;apply 0;idac_error 1.02;ohms 100;run 1")[-1]
        self.assertAlmostEqual(s["temp"], 0, delta=0.05)
        self.assertEqual(sim("sensor 1;apply 0;ohms 100;run 1;trim_for 500")[-1]["trim"], 0)  # not plausible


class Faults(unittest.TestCase):
    def test_dead_adc_and_recovery(self):
        out = sim("dead 1;run 2;dead 0;ohms 10;tc_at 50;run 2")
        self.assertEqual([s["faults"] for s in out[:2]], [ADC, ADC])
        self.assertIsNone(out[0]["temp"])
        self.assertAlmostEqual(out[-1]["temp"], 50, delta=0.1)

    def test_damaged_reply_is_not_used(self):
        out = sim("ohms 10;tc_at 50;run 2;corrupt 1;run 3")
        self.assertIn(ADC, [s["faults"] for s in out])
        for s in out:
            if s["temp"] is not None:
                self.assertAlmostEqual(s["temp"], 50, delta=0.1)

    def test_adc_reset_is_noticed(self):
        out = sim("ohms 10;tc_at 50;run 2;adc_reset 0;run 3")
        self.assertTrue(any(s["faults"] for s in out[2:]))
        self.assertAlmostEqual(out[-1]["temp"], 50, delta=0.1)

    def test_supply(self):
        s = sim("avdd 2.8;ohms 10;tc_at 50;run 2")[-1]
        self.assertTrue(s["faults"] & SUPPLY)
        self.assertAlmostEqual(s["avdd"], 2.8, delta=0.01)

    def test_average_settles(self):
        out = sim("average 8;apply 0;ohms 10;tc_at 50;run 8;tc_at 60;run 60")
        self.assertAlmostEqual(out[7]["temp"], 50, delta=0.1)
        self.assertTrue(50.5 < out[8]["temp"] < 52)
        self.assertAlmostEqual(out[-1]["temp"], 60, delta=0.1)


if __name__ == "__main__":
    unittest.main()
