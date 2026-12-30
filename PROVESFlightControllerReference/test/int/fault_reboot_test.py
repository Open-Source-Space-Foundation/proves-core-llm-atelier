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

import pytest
from common import (
    MODE_MANAGER,
    RESET_MANAGER,
    ensure_normal_mode,
    get_current_mode,
    get_safe_mode_reason,
    proves_send_and_assert_command,
    reset_and_await_boot,
)
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.uart_only]

fatal_handler = "CdhCore.fatalHandler"
QUICK_FAULT_LIMIT = 3
ON_SIM = bool(os.environ.get("PROVES_FLIGHT_CLOCK_FILE"))


def _inject(api: IntegrationTestAPI, kind: str, fault_state: dict[str, bool]) -> int:
    """Raise a fault on a cleared history. Skips on an image without fault injection.

    Event times restart at every boot, so the checks that follow search the cleared history from its start (0)
    rather than after a wall-clock TimeType.
    """
    api.clear_histories()
    api.send_command(f"{RESET_MANAGER}.INJECT_FAULT", [kind])
    # native_sim always builds fault injection in. Do not wait there: the fault usually reboots before its own
    # events downlink, and a fast sim runs minutes of flight time per wall second of waiting.
    if not ON_SIM and api.await_event(
        f"{RESET_MANAGER}.FaultInjectionDisabled", start=0, timeout=2
    ):
        pytest.skip("image built without CONFIG_PROVES_FAULT_INJECTION (flight build)")
    fault_state["injected"] = True
    return 0


@pytest.fixture(autouse=True)
def normal_mode(fprime_test_api: IntegrationTestAPI, start_gds):
    """Start in NORMAL and clear quickFaults via WARM_RESET in teardown whenever a fault was injected."""
    fault_state = {"injected": False}
    ensure_normal_mode(fprime_test_api)
    try:
        yield fault_state
    finally:
        ensure_normal_mode(fprime_test_api)
        if fault_state["injected"]:
            # Reset quickFaults regardless of ON_SIM so hardware RP2350 builds with
            # CONFIG_PROVES_FAULT_INJECTION=y do not hit QUICK_FAULT_LIMIT after case 3.
            reset_and_await_boot(fprime_test_api, "WARM_RESET", timeout=20)
            ensure_normal_mode(fprime_test_api)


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
    fprime_test_api: IntegrationTestAPI, normal_mode: dict[str, bool], kind: str
):
    start = _inject(fprime_test_api, kind, normal_mode)

    # A reboot at once, not after the external watchdog's 44 s. On the sim the 20 s timeout is wall time,
    # which a fast sim stretches past 44 flight seconds, so also check that the watchdog never stopped.
    fprime_test_api.assert_event(
        "CdhCore.version.FrameworkVersion", start=start, timeout=20
    )
    fprime_test_api.assert_event_count(
        0, "ReferenceDeployment.watchdog.WatchdogStop", start=start
    )
    fprime_test_api.assert_event(
        f"{MODE_MANAGER}.UnintendedRebootDetected", start=start, timeout=10
    )
    assert get_current_mode(fprime_test_api) == "SAFE_MODE"
    assert get_safe_mode_reason(fprime_test_api) == "SYSTEM_FAULT"


def test_fault_loop_stops_after_three_quick_fault_reboots(
    fprime_test_api: IntegrationTestAPI, normal_mode: dict[str, bool]
):
    """After three quick fault reboots a FATAL leaves the board answering, then reboots later; a reset clears the count."""
    api = fprime_test_api
    for _ in range(QUICK_FAULT_LIMIT):
        start = _inject(api, "FATAL_EVENT", normal_mode)
        api.assert_event("CdhCore.version.FrameworkVersion", start=start, timeout=20)

    # The fourth FATAL does not reboot at once: the board stays in SYSTEM_FAULT safe mode and takes commands
    start = _inject(api, "FATAL_EVENT", normal_mode)
    suppressed = api.assert_event(
        f"{fatal_handler}.FatalRebootSuppressed", start=start, timeout=5
    )
    assert suppressed.args[1].val == QUICK_FAULT_LIMIT
    reboot_in_s = suppressed.args[2].val
    assert reboot_in_s > 20
    time.sleep(10)
    api.assert_event_count(0, "CdhCore.version.FrameworkVersion", start=0)
    proves_send_and_assert_command(api, "CdhCore.cmdDisp.CMD_NO_OP")
    assert get_safe_mode_reason(api) == "SYSTEM_FAULT"

    # It reboots later, in case the fault left a thread hung, and that reboot is counted
    api.clear_histories()
    time.sleep(reboot_in_s)
    api.assert_event("CdhCore.version.FrameworkVersion", start=0, timeout=20)

    # A kernel fault cannot continue, so it still reboots (slowly, past the limit) and is counted.
    # The 30 s delay runs with interrupts off, which stops the sim's flight clock, so only its upper bound is
    # checked here, in wall time: 30 s at real-time speed plus the boot.
    start = _inject(api, "KERNEL_PANIC", normal_mode)
    api.assert_event("CdhCore.version.FrameworkVersion", start=start, timeout=60)
    start = _inject(api, "FATAL_EVENT", normal_mode)
    suppressed = api.assert_event(
        f"{fatal_handler}.FatalRebootSuppressed", start=start, timeout=5
    )
    assert suppressed.args[1].val == QUICK_FAULT_LIMIT + 2

    # A commanded reset clears the count: the next FATAL reboots at once again
    reset_and_await_boot(api, "WARM_RESET", timeout=20)
    start = _inject(api, "FATAL_EVENT", normal_mode)
    api.assert_event("CdhCore.version.FrameworkVersion", start=start, timeout=20)
    api.assert_event_count(0, f"{fatal_handler}.FatalRebootSuppressed", start=start)
