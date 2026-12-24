"""
face1_idle_probe_test.py:

Scratch-branch probe, not for merge. Powers face 0 and face 1, sends nothing
else for 90 s, and reports whether the 1 Hz rate group slipped, health called
its ping late, or the watchdog component was stopped. On the CI bench the
face 1 devices fail to initialize.
"""

import time

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.requires_face, pytest.mark.uart_only]

WATCH_SECONDS = 90
COUNTED = (
    "rateGroup1Hz.RateGroupCycleSlip",
    "rateGroup50Hz.RateGroupCycleSlip",
    "HLTH_PING_WARN",
    "HLTH_PING_LATE",
    "WatchdogStop",
    "UnintendedRebootDetected",
    "DeviceInitFailed",
)


def _count(fprime_test_api: IntegrationTestAPI) -> dict:
    """Count the watched events in the event history."""
    counts = dict.fromkeys(COUNTED, 0)
    for event in fprime_test_api.event_history.retrieve():
        name = event.template.get_full_name()
        for key in COUNTED:
            if name.endswith(key):
                counts[key] += 1
    return counts


@pytest.mark.parametrize("faces", [("face0",), ("face0", "face1")])
def test_idle_with_faces_on(fprime_test_api: IntegrationTestAPI, faces):
    """Faces on, 90 s of silence, then the event counts."""
    for face in faces:
        proves_send_and_assert_command(
            fprime_test_api, f"ReferenceDeployment.{face}LoadSwitch.TURN_ON"
        )
    fprime_test_api.clear_histories()
    time.sleep(WATCH_SECONDS)
    counts = _count(fprime_test_api)
    print(f"PROBE faces={faces} after {WATCH_SECONDS} s: {counts}")
    for face in faces:
        try:
            proves_send_and_assert_command(
                fprime_test_api, f"ReferenceDeployment.{face}LoadSwitch.TURN_OFF"
            )
        except AssertionError:
            print(f"PROBE {face} TURN_OFF got no reply")
    stalled = {
        k: counts[k]
        for k in ("HLTH_PING_LATE", "WatchdogStop", "UnintendedRebootDetected")
        if counts[k]
    }
    assert not stalled, f"1 Hz group stalled with {faces} on: {counts}"


DETUMBLE = "ReferenceDeployment.detumbleManager"
FORCED_PULSE = [
    ("TORQUE_DURATION_PRM_SET", ['{"seconds": 8, "useconds": 0}']),
    ("COOLDOWN_DURATION_PRM_SET", ['{"seconds": 20, "useconds": 0}']),
    ("DEADBAND_LOWER_THRESHOLD_PRM_SET", [0.0]),
    ("DEADBAND_UPPER_THRESHOLD_PRM_SET", [0.0]),
    ("BDOT_MAX_THRESHOLD_PRM_SET", [0.0]),
]
DEFAULTS = [
    ("BDOT_MAX_THRESHOLD_PRM_SET", [720.0]),
    ("DEADBAND_UPPER_THRESHOLD_PRM_SET", [8.0]),
    ("DEADBAND_LOWER_THRESHOLD_PRM_SET", [5.0]),
    ("TORQUE_DURATION_PRM_SET", ['{"seconds": 0, "useconds": 320000}']),
    ("COOLDOWN_DURATION_PRM_SET", ['{"seconds": 0, "useconds": 20000}']),
]


@pytest.mark.parametrize("repeat", [1, 2, 3])
def test_detumble_auto_with_dead_face(fprime_test_api: IntegrationTestAPI, repeat):
    """Face 0 and face 1 on, one SET_MODE AUTO with forced pulses, 90 s of silence."""
    for face in ("face0", "face1"):
        proves_send_and_assert_command(
            fprime_test_api, f"ReferenceDeployment.{face}LoadSwitch.TURN_ON"
        )
    for name, args in FORCED_PULSE:
        proves_send_and_assert_command(fprime_test_api, f"{DETUMBLE}.{name}", args)
    proves_send_and_assert_command(fprime_test_api, f"{DETUMBLE}.SET_MODE", ["AUTO"])
    fprime_test_api.clear_histories()
    time.sleep(WATCH_SECONDS)
    counts = _count(fprime_test_api)
    print(f"PROBE auto repeat={repeat} after {WATCH_SECONDS} s: {counts}")
    cleanup = [(f"{DETUMBLE}.SET_MODE", ["DISABLED"])]
    cleanup += [(f"{DETUMBLE}.{name}", args) for name, args in DEFAULTS]
    cleanup += [
        (f"ReferenceDeployment.{face}LoadSwitch.TURN_OFF", None)
        for face in ("face0", "face1")
    ]
    for command, args in cleanup:
        try:
            proves_send_and_assert_command(fprime_test_api, command, args)
        except AssertionError:
            print(f"PROBE {command} got no reply")
    stalled = {
        k: counts[k]
        for k in ("HLTH_PING_LATE", "WatchdogStop", "UnintendedRebootDetected")
        if counts[k]
    }
    assert not stalled, f"1 Hz group stalled in detumble AUTO with face 1 on: {counts}"
