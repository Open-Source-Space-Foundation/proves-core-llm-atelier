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
