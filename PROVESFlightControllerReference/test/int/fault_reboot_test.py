"""
fault_reboot_test.py:

Every fault path reboots the board at once, and the next boot lands in SYSTEM_FAULT safe mode.
ResetManager.INJECT_FAULT raises each fault on purpose.

The command works only in images built with CONFIG_PROVES_FAULT_INJECTION (native_sim turns it on);
on a flight build every case skips. STACK_OVERFLOW needs the RP2350's hardware stack guard, so it
needs a flight board running such an image: native_sim has no stack guard.
"""

import os
from datetime import datetime

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.models.serialize.time_type import TimeType
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.uart_only]

reset_manager = "ReferenceDeployment.resetManager"
mode_manager = "ReferenceDeployment.modeManager"
ON_SIM = bool(os.environ.get("PROVES_FLIGHT_CLOCK_FILE"))


def _read_event_arg(api: IntegrationTestAPI, command: str, event: str) -> str:
    api.clear_histories()
    proves_send_and_assert_command(api, f"{mode_manager}.{command}")
    return str(api.assert_event(f"{mode_manager}.{event}", timeout=5).args[0].val)


def _exit_safe_mode(api: IntegrationTestAPI) -> None:
    if _read_event_arg(api, "GET_CURRENT_MODE", "CurrentModeReading") == "SAFE_MODE":
        proves_send_and_assert_command(
            api,
            f"{mode_manager}.EXIT_SAFE_MODE",
            events=[f"{mode_manager}.ExitingSafeMode"],
        )


@pytest.fixture(autouse=True)
def normal_mode(fprime_test_api: IntegrationTestAPI, start_gds):
    """Start each test in NORMAL, and leave the board in NORMAL after its fault reboot."""
    _exit_safe_mode(fprime_test_api)
    yield
    _exit_safe_mode(fprime_test_api)


@pytest.mark.parametrize(
    "kind",
    [
        "FATAL_EVENT",
        "FAILED_ASSERT",
        "KERNEL_PANIC",
        pytest.param(
            "STACK_OVERFLOW",
            marks=pytest.mark.skipif(
                ON_SIM, reason="native_sim has no hardware stack guard"
            ),
        ),
    ],
)
def test_fault_reboots_into_system_fault_safe_mode(
    fprime_test_api: IntegrationTestAPI, kind: str
):
    start = TimeType().set_datetime(
        datetime.now(), time_base=TimeType.TimeBase("TB_DONT_CARE")
    )

    fprime_test_api.send_command(f"{reset_manager}.INJECT_FAULT", [kind])
    if fprime_test_api.await_event(
        f"{reset_manager}.FaultInjectionDisabled", start=start, timeout=2
    ):
        pytest.skip("image built without CONFIG_PROVES_FAULT_INJECTION (flight build)")

    # A reboot at once, not after the external watchdog's 44 s. On the sim the 20 s timeout is wall time,
    # which a fast sim stretches past 44 flight seconds, so also check that the watchdog never stopped.
    fprime_test_api.assert_event(
        "CdhCore.version.FrameworkVersion", start=start, timeout=20
    )
    fprime_test_api.assert_event_count(
        0, "ReferenceDeployment.watchdog.WatchdogStop", start=start
    )
    fprime_test_api.assert_event(
        f"{mode_manager}.UnintendedRebootDetected", start=start, timeout=10
    )
    assert (
        _read_event_arg(fprime_test_api, "GET_CURRENT_MODE", "CurrentModeReading")
        == "SAFE_MODE"
    )
    assert (
        _read_event_arg(
            fprime_test_api, "GET_SAFE_MODE_REASON", "CurrentSafeModeReasonReading"
        )
        == "SYSTEM_FAULT"
    )
