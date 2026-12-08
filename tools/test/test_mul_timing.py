import importlib.util
from pathlib import Path
import unittest
spec = importlib.util.spec_from_file_location('timing', Path(__file__).parents[1]/'analyze_mul_timing.py')
timing = importlib.util.module_from_spec(spec)
spec.loader.exec_module(timing)


def event(cycle, event, why, times):
    return [f'SL1 c={cycle} l=85 e={event} i=132 j=133 k={k} a={times[2*k]:010X} b={times[2*k+1]:010X} w={why} z=2'
            for k in range(4)]


class Timing(unittest.TestCase):
    def test_wrap_worker_duration_and_boundary_fragments(self):
        lines=event(1,3,0,[timing.MASK-638975,638976,1,2,0,0,0,0])
        rows=list(timing.records(lines))
        self.assertEqual(len(rows),1)
        self.assertAlmostEqual(rows[0]['worker_us'],20)
        self.assertEqual(rows[0]['local'],133)
        self.assertEqual(rows[0]['lost'],2)
        self.assertFalse(list(timing.records(lines[1:])))
        self.assertFalse(list(timing.records(lines[:2]+lines[3:])))

    def test_duplicate_k0_and_interleaved_events_do_not_mix(self):
        a=event(7,2,0,[100,100,0,0,0,0,0,0])
        b=event(7,3,1,[99,33,22,10,0,0,0,0])
        rows=list(timing.records(a[:2]+b+a))
        self.assertEqual(len(rows),2)
        self.assertEqual(rows[1]['tx_error_dtu'],0)

    def test_advance_mapping_radio_setup_and_actual_poll(self):
        rows=list(timing.records(event(19,5,0,[100,200,300,400,0,0,0,0])+event(19,6,0,[400,500,100000000,600,0,0,0,0])+event(19,7,0,[1234,1234,0,0,0,0,0,0])))
        self.assertAlmostEqual(rows[0]['software_prepare_us'],200/timing.DTU_US)
        self.assertAlmostEqual(rows[1]['configured_lead_us'],99999500/timing.DTU_US)
        self.assertEqual(rows[2]['poll_error_dtu'],0)

    def test_ranging_audit_status_and_stage(self):
        rows = list(timing.records(
            event(20,4,3,[100,33100,3,0,0,0,0,0])
            + event(20,4,4,[900,0x4400,0x56781234,0x10,0,0,0,0])
            + event(20,6,3,[1000,500,0x408,0x11,0,0,0,0])
            + event(20,7,0,[1000,1000,0x11,0,0,0,0,0])))
        self.assertTrue(rows[0]['follower_unseen'] and rows[0]['insufficient_lead'])
        self.assertEqual(rows[1]['raw_rx_dtu'],900)
        self.assertTrue(rows[1]['lde_done'])
        self.assertEqual(rows[1]['first_path_index'],0x1234)
        self.assertEqual(rows[1]['first_path_amplitude1'],0x5678)
        self.assertEqual(rows[2]['warning_status'],0x408)
        self.assertEqual(rows[3]['stage'],0x11)
        self.assertEqual(rows[3]['tx_error_dtu'],0)
