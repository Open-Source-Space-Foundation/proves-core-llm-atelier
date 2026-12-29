"""
reset_manager_test.py:

Integration tests for the Reset Manager component.
"""

import time

import pytest
from common import RESET_MANAGER, reset_and_await_boot
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.uart_only]

resetManager = RESET_MANAGER
watchdog = "ReferenceDeployment.watchdog"


def test_01_cold_reset(fprime_test_api: IntegrationTestAPI, start_gds):
    """COLD_RESET stops feeding the external watchdog, which power-cycles the board after ~44 s.

    With JP6 open there is no watchdog, and ResetManager resets the MCU after 60 s instead.
    """
    fprime_test_api.clear_histories()
    fprime_test_api.send_command(f"{resetManager}.COLD_RESET")
    fprime_test_api.assert_event(
        f"{resetManager}.INITIATE_COLD_RESET", start=0, timeout=5
    )
    fprime_test_api.assert_event(f"{watchdog}.WatchdogStop", start=0, timeout=5)

    # Assert FPrime restarted by checking for FrameworkVersion event
    fprime_test_api.assert_event(
        "CdhCore.version.FrameworkVersion", start=0, timeout=90
    )
    # A commanded cold reset is a clean shutdown: no SYSTEM_FAULT safe mode on the next boot.
    # ModeManager reports an unintended reboot ~3 s into boot, so give it time to appear.
    time.sleep(5)
    fprime_test_api.assert_event_count(
        0, "ReferenceDeployment.modeManager.UnintendedRebootDetected", start=0
    )


def test_02_warm_reset(fprime_test_api: IntegrationTestAPI, start_gds):
    """Test that we can initiate a warm reset"""
    reset_and_await_boot(fprime_test_api, "WARM_RESET", timeout=15)
