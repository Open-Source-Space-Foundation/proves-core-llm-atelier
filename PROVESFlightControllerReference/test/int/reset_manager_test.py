"""
reset_manager_test.py:

Integration tests for the Reset Manager component.
"""

import time
from datetime import datetime

import pytest
from fprime_gds.common.models.serialize.time_type import TimeType
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.uart_only]

resetManager = "ReferenceDeployment.resetManager"
watchdog = "ReferenceDeployment.watchdog"


def test_01_cold_reset(fprime_test_api: IntegrationTestAPI, start_gds):
    """COLD_RESET stops feeding the external watchdog, which power-cycles the board after ~44 s.

    With JP6 open there is no watchdog, and ResetManager resets the MCU after 60 s instead.
    """
    start: TimeType = TimeType().set_datetime(
        datetime.now(), time_base=TimeType.TimeBase("TB_DONT_CARE")
    )

    fprime_test_api.send_command(f"{resetManager}.COLD_RESET")
    fprime_test_api.assert_event(
        f"{resetManager}.INITIATE_COLD_RESET", start=start, timeout=5
    )
    fprime_test_api.assert_event(f"{watchdog}.WatchdogStop", start=start, timeout=5)

    # Assert FPrime restarted by checking for FrameworkVersion event
    fprime_test_api.assert_event(
        "CdhCore.version.FrameworkVersion", start=start, timeout=90
    )
    # A commanded cold reset is a clean shutdown: no SYSTEM_FAULT safe mode on the next boot.
    # ModeManager reports an unintended reboot ~3 s into boot, so give it time to appear.
    time.sleep(5)
    fprime_test_api.assert_event_count(
        0, "ReferenceDeployment.modeManager.UnintendedRebootDetected", start=start
    )


def test_02_warm_reset(fprime_test_api: IntegrationTestAPI, start_gds):
    """Test that we can initiate a warm reset"""
    start: TimeType = TimeType().set_datetime(
        datetime.now(), time_base=TimeType.TimeBase("TB_DONT_CARE")
    )

    fprime_test_api.send_command(f"{resetManager}.WARM_RESET")

    # Assert FPrime restarted by checking for FrameworkVersion event
    fprime_test_api.assert_event(
        "CdhCore.version.FrameworkVersion", start=start, timeout=15
    )
