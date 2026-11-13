"""ULog numerical regressions independent of model descriptions.

Author: Original contributors: see Git history; Codex (M6 context regression).
Date: 2026-11-13 (M6 context regression).
Module: Flight Review tests.
"""

import json
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest

import numpy as np
from pyulog import ULog

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from analysis import build_analysis, exceedances, stats


def write_sample_ulog(path):
    """Small real-format ULog with independently known battery/landed values."""
    content = bytearray(b"ULog\x01\x12\x35\x01" + struct.pack("<Q", 1_000_000))

    def message(kind, payload):
        content.extend(struct.pack("<HB", len(payload), ord(kind)) + payload)

    message("F", b"battery_status:uint64_t timestamp;float voltage_v;float current_a;float remaining;float temperature;uint8_t warning;")
    message("F", b"vehicle_land_detected:uint64_t timestamp;bool landed;")
    message("A", struct.pack("<BH", 0, 1) + b"battery_status")
    message("A", struct.pack("<BH", 0, 2) + b"vehicle_land_detected")
    for i, voltage in enumerate([17.0, 16.0, 15.0, 14.0, 16.5]):
        t = 1_000_000 + i*1_000_000
        message("D", struct.pack("<HQffffB", 1, t, voltage, 2.0, 0.8-i*0.05, 25.0, 0))
        message("D", struct.pack("<HQ?", 2, t, i in (0, 4)))
    path.write_bytes(content)


class AnalysisTest(unittest.TestCase):
    def test_task_focus_does_not_invent_missing_log_metrics(self):
        """A frozen route and requested focus cannot substitute for missing flight data."""
        session = {
            "flightId": "m6-fixed-ulog-flight",
            "monitoringTopics": ["gps", "route", "attitude", "battery"],
            "routeReferenceValid": True,
            "missionUpload": {"draftId": "verified-draft", "revision": 3, "verified": True},
            "returnSetting": {"parameterName": "RTL_RETURN_ALT", "requestedValue": 10.0},
            "mission": {"items": [
                {"command": 16, "frame": 3, "coordinate": {"latitude": 30, "longitude": 103}},
                {"command": 16, "frame": 3, "coordinate": {"latitude": 30.001, "longitude": 103.001}},
            ]},
        }
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sample.ulg"
            write_sample_ulog(path)
            result, _plots = build_analysis(ULog(str(path)), session)
        self.assertEqual(result["flightId"], session["flightId"])
        self.assertEqual(result["metrics"]["batteries"][0]["voltage_v"]["min"], 14)
        self.assertFalse(result["metrics"]["gps"]["available"])
        self.assertFalse(result["metrics"]["routeComparison"]["available"])
        self.assertFalse(result["metrics"]["attitudeTracking"]["available"])
        self.assertEqual(result["dataQuality"]["state"], "partial")
        json.dumps(result, allow_nan=False)

    def test_real_ulog_filters_ground_and_preserves_missing_items(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/"sample.ulg"
            write_sample_ulog(path)
            result, _plots = build_analysis(ULog(str(path)))
        self.assertEqual(result["summary"]["logDurationS"], 4)
        self.assertEqual(result["summary"]["airborneDurationS"], 3)
        self.assertEqual(result["metrics"]["batteries"][0]["voltage_v"]["min"], 14)
        self.assertEqual(result["metrics"]["batteries"][0]["voltage_v"]["max"], 16)
        self.assertFalse(result["metrics"]["gps"]["available"])
        self.assertEqual(result["dataQuality"]["state"], "partial")
        json.dumps(result, allow_nan=False)

    def test_gap_does_not_create_continuous_anomaly(self):
        events = exceedances(np.array([0., 0.5, 10., 10.5]), np.array([6., 6., 6., 6.]),
                             lambda v: v > 5, 2, "test", "test", {"value": 5})
        self.assertEqual(events, [])

    def test_nan_and_invalid_values_are_not_zero(self):
        result = stats([0, 1], [np.nan, np.inf], "V", "test")
        self.assertFalse(result["available"])
        self.assertNotIn("min", result)

    def test_yaw_wrap_and_bounded_setpoint_alignment(self):
        def quat(degrees):
            radians = np.deg2rad(np.array(degrees))/2
            return {"q[0]": np.cos(radians), "q[1]": np.zeros(len(degrees)),
                    "q[2]": np.zeros(len(degrees)), "q[3]": np.sin(radians)}
        actual = {"timestamp": np.array([1e6, 1.1e6, 4e6]), **quat([179, 179, 179])}
        desired = {"timestamp": np.array([1e6]),
                   **{key.replace("q[", "q_d["): value for key, value in quat([-179]).items()}}
        topics = [SimpleNamespace(name="vehicle_attitude", multi_id=0, data=actual),
                  SimpleNamespace(name="vehicle_attitude_setpoint", multi_id=0, data=desired)]
        class FakeLog:
            start_timestamp, last_timestamp = 1_000_000, 4_000_000
            msg_info_dict, initial_parameters = {}, {}
            changed_parameters, logged_messages, dropouts = [], [], []
            data_list = topics
            def get_dataset(self, name, instance=0):
                for topic in topics:
                    if topic.name == name:
                        return topic
                raise KeyError(name)
        report, _ = build_analysis(FakeLog())
        yaw = report["metrics"]["attitudeTracking"]["yaw"]
        self.assertAlmostEqual(yaw["maxAbs"], 2)
        self.assertEqual(yaw["sampleCount"], 2)

    def test_route_parallel_offset_and_missing_plan(self):
        times = np.array([1e6, 1.5e6, 2e6])
        topics = [SimpleNamespace(name="vehicle_global_position", multi_id=0,
                                  data={"timestamp": times, "lat": np.full(3, 0.0001),
                                        "lon": np.array([120.0002, 120.0005, 120.0008])}),
                  SimpleNamespace(name="vehicle_land_detected", multi_id=0,
                                  data={"timestamp": times, "landed": np.zeros(3)})]
        class FakeLog:
            start_timestamp, last_timestamp = 1_000_000, 2_000_000
            msg_info_dict, initial_parameters = {}, {}
            changed_parameters, logged_messages, dropouts = [], [], []
            data_list = topics
            def get_dataset(self, name, instance=0):
                for topic in topics:
                    if topic.name == name:
                        return topic
                raise KeyError(name)
        session = {"routeReferenceValid": True, "mission": {"items": [
            {"command": 16, "frame": 3, "coordinate": {"latitude": 0, "longitude": 120}},
            {"command": 16, "frame": 3, "coordinate": {"latitude": 0, "longitude": 120.001}}]}}
        report, plots = build_analysis(FakeLog(), session)
        route = report["metrics"]["routeComparison"]
        distance = route["nearestPlannedSegmentDistance"]
        self.assertTrue(route["available"])
        self.assertEqual(distance["sampleCount"], 3)
        # 0.0001 latitude degrees at the equator is approximately 11.12 metres.
        self.assertAlmostEqual(distance["min"], 11.12, delta=0.03)
        self.assertAlmostEqual(distance["max"], 11.12, delta=0.03)
        self.assertIn("route", plots)
        self.assertFalse(route["courseDeviation"]["available"])
        report, plots = build_analysis(FakeLog())
        self.assertFalse(report["metrics"]["routeComparison"]["available"])
        self.assertNotIn("route", plots)


if __name__ == "__main__":
    unittest.main()
