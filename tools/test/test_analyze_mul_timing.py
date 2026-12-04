import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from analyze_mul_timing import MASK, records


class SlotTiming(unittest.TestCase):
    def test_lead_is_available_for_miss_categories_across_wrap(self):
        def trace(why):
            origin = MASK - 30000
            timestamps = [(origin+offset) & MASK for offset in (0,100,200,300,400,500,600)]
            timestamps.append(275)
            return [f'SL1 c=2 l=86 e=1 i=0 j=0 k={part} a={timestamps[part*2]:010X} '
                    f'b={timestamps[part*2+1]:010X} w={why} z=0' for part in range(4)]

        late_before, late_after, warning, rejected = [
            next(records(trace(why))) for why in (1, 5, 6, 8)]
        self.assertAlmostEqual(late_before['rx_to_dispatch_us'], 100 / 63897.6)
        self.assertAlmostEqual(late_before['first_check_lead_us'], 300 / 63897.6)
        self.assertIsNone(late_before['prepared_lead_us'])
        self.assertLess(late_after['prepared_lead_us'], late_after['required_lead_us'])
        self.assertAlmostEqual(warning['rx_to_arm_us'], 500 / 63897.6)
        self.assertIsNone(rejected['first_check_lead_us'])


if __name__ == '__main__':
    unittest.main()
