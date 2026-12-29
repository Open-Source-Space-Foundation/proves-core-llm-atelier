"""
ina219_polling_test.py:

Bench test that reading the system INA219 from the ground does not stall the 1 Hz rate group.
GetPower runs on the command thread while powerMonitor reads the same chip on the 1 Hz group.
Unserialized, one thread's reads clear the other's conversion-ready flag, and the 1 Hz group
waits for the next GetPower to finish its read, late enough for the health check and watchdog
to reset the board.
"""

import time

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [
    pytest.mark.requires_face,
    pytest.mark.uart_only(
        reason="Polls GetPower at 2 Hz for 60 s; half-duplex LoRa cannot sustain this rate"
    ),
]

ina219SysManager = "ReferenceDeployment.ina219SysManager"
FACE_LOAD_SWITCHES = [
    "ReferenceDeployment.face0LoadSwitch",
    "ReferenceDeployment.face1LoadSwitch",
]
STALL_EVENTS = [
    "ReferenceDeployment.rateGroup1Hz.RateGroupCycleSlip",
    "CdhCore.health.HLTH_PING_WARN",
    "CdhCore.health.HLTH_PING_LATE",
    "ReferenceDeployment.watchdog.WatchdogStop",
    # A stall the last poll never frees ends in a watchdog reset with no WatchdogStop event
    "ReferenceDeployment.modeManager.UnintendedRebootDetected",
]
POLL_PERIOD_S = 0.5
POLL_DURATION_S = 60


def test_01_power_polling_keeps_1hz_group_on_time(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """Poll GetPower at 2 Hz for 60 s with faces 0 and 1 on: no 1 Hz slip, late ping, watchdog stop or reboot."""
    stalls = [
        fprime_test_api.get_event_subhistory(fprime_test_api.get_event_pred(name))
        for name in STALL_EVENTS
    ]
    try:
        for load_switch in FACE_LOAD_SWITCHES:
            proves_send_and_assert_command(fprime_test_api, f"{load_switch}.TURN_ON")

        polls = 0
        end = time.monotonic() + POLL_DURATION_S
        while time.monotonic() < end:
            next_poll = time.monotonic() + POLL_PERIOD_S
            proves_send_and_assert_command(
                fprime_test_api, f"{ina219SysManager}.GetPower"
            )
            polls += 1
            time.sleep(max(0.0, next_poll - time.monotonic()))

        # The health check reports a late ping a few seconds after the stall
        time.sleep(5)
        seen = [
            f"{event.template.get_full_name()} at {event.time}"
            for history in stalls
            for event in history.retrieve()
        ]
        assert not seen, f"1 Hz group stalled during {polls} GetPower polls: {seen}"
    finally:
        for history in stalls:
            try:
                fprime_test_api.remove_event_subhistory(history)
            except Exception as err:
                print(f"ina219_polling_test cleanup failed removing subhistory: {err}")
        for load_switch in FACE_LOAD_SWITCHES:
            try:
                proves_send_and_assert_command(
                    fprime_test_api, f"{load_switch}.TURN_OFF"
                )
            except Exception as err:
                print(
                    f"ina219_polling_test cleanup failed turning off {load_switch}: {err}"
                )
