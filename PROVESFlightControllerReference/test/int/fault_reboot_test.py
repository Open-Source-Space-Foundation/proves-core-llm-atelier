"""
fault_reboot_test.py:

Every fault path reboots the board at once, and the next boot lands in SYSTEM_FAULT safe mode.
After three quick fault reboots a FATAL no longer reboots, so a fault that comes back at every boot
leaves a board that still answers. ResetManager.INJECT_FAULT raises each fault on purpose.

The command works only in images built with CONFIG_PROVES_FAULT_INJECTION (native_sim turns it on);
on a flight build every case skips. STACK_OVERFLOW needs the RP2350's hardware stack guard, so it
needs a flight board running such an image: native_sim has no stack guard.
"""

import os
import time
from datetime import datetime

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.models.serialize.time_type import TimeType
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.uart_only]

reset_manager = "ReferenceDeployment.resetManager"
mode_manager = "ReferenceDeployment.modeManager"
fatal_handler = "CdhCore.fatalHandler"
QUICK_FAULT_LIMIT = 3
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


def _inject(api: IntegrationTestAPI, kind: str) -> int:
    """Raise a fault on a cleared history. Skips on an image without fault injection.

    Event times restart at every boot, so the checks that follow search the cleared history from its start (0)
    rather than after a time.
    """
    api.clear_histories()
    api.send_command(f"{reset_manager}.INJECT_FAULT", [kind])
    # native_sim always builds fault injection in. Do not wait there: the fault usually reboots before its own
    # events downlink, and a fast sim runs minutes of flight time per wall second of waiting.
    if not ON_SIM and api.await_event(
        f"{reset_manager}.FaultInjectionDisabled", start=0, timeout=2
    ):
        pytest.skip("image built without CONFIG_PROVES_FAULT_INJECTION (flight build)")
    return 0


def _power_cycle(api: IntegrationTestAPI) -> None:
    """COLD_RESET: the external watchdog power-cycles the board, which clears the fault reboot count."""
    api.clear_histories()
    api.send_command(f"{reset_manager}.COLD_RESET")
    api.assert_event("CdhCore.version.FrameworkVersion", start=0, timeout=90)


@pytest.fixture(autouse=True)
def normal_mode(fprime_test_api: IntegrationTestAPI, start_gds):
    """Start each test in NORMAL with no fault reboots counted, and leave the board in NORMAL after it."""
    if ON_SIM:
        # Each test's faults count towards the fault reboot loop limit; a power cycle starts the count over.
        # Flight images answer INJECT_FAULT with FaultInjectionDisabled, so the bench skips this 44 s wait.
        _power_cycle(fprime_test_api)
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


def test_fault_loop_stops_after_three_quick_fault_reboots(
    fprime_test_api: IntegrationTestAPI,
):
    """After three quick fault reboots a FATAL leaves the board answering, then reboots later; a reset clears the count."""
    api = fprime_test_api
    for _ in range(QUICK_FAULT_LIMIT):
        start = _inject(api, "FATAL_EVENT")
        api.assert_event("CdhCore.version.FrameworkVersion", start=start, timeout=20)

    # The fourth FATAL does not reboot at once: the board stays in SYSTEM_FAULT safe mode and takes commands
    start = _inject(api, "FATAL_EVENT")
    suppressed = api.assert_event(
        f"{fatal_handler}.FatalRebootSuppressed", start=start, timeout=5
    )
    assert suppressed.args[1].val == QUICK_FAULT_LIMIT
    reboot_in_s = suppressed.args[2].val
    assert reboot_in_s > 20
    time.sleep(10)
    api.assert_event_count(0, "CdhCore.version.FrameworkVersion", start=0)
    proves_send_and_assert_command(api, "CdhCore.cmdDisp.CMD_NO_OP")
    assert (
        _read_event_arg(api, "GET_SAFE_MODE_REASON", "CurrentSafeModeReasonReading")
        == "SYSTEM_FAULT"
    )

    # It reboots later, in case the fault left a thread hung, and that reboot is counted
    api.clear_histories()
    time.sleep(reboot_in_s)
    api.assert_event("CdhCore.version.FrameworkVersion", start=0, timeout=20)

    # A kernel fault cannot continue, so it still reboots (slowly, past the limit) and is counted
    # The 30 s delay runs with interrupts off, which stops the sim's flight clock, so only its upper bound is
    # checked here, in wall time: 30 s at real-time speed plus the boot.
    start = _inject(api, "KERNEL_PANIC")
    api.assert_event("CdhCore.version.FrameworkVersion", start=start, timeout=60)
    start = _inject(api, "FATAL_EVENT")
    suppressed = api.assert_event(
        f"{fatal_handler}.FatalRebootSuppressed", start=start, timeout=5
    )
    assert suppressed.args[1].val == QUICK_FAULT_LIMIT + 2

    # A commanded reset clears the count: the next FATAL reboots at once again
    api.clear_histories()
    api.send_command(f"{reset_manager}.WARM_RESET")
    api.assert_event("CdhCore.version.FrameworkVersion", start=0, timeout=20)
    start = _inject(api, "FATAL_EVENT")
    api.assert_event("CdhCore.version.FrameworkVersion", start=start, timeout=20)
    api.assert_event_count(0, f"{fatal_handler}.FatalRebootSuppressed", start=start)
