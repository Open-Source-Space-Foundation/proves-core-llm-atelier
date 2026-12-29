"""
detumble_params_test.py:

Checks that a detumble duration whose useconds is 1 s or more runs as the longer
interval instead of asserting on the rate group and resetting the board (audit
finding F024). It sets TORQUE_DURATION and COOLDOWN_DURATION to {0, 1500000}
and runs detumble through a whole hysteresis pulse.

On a stationary bench the angular rate is near zero, so the test sets the
deadband and BDOT_MAX_THRESHOLD to 0, which makes every cycle a hysteresis
pulse. Teardown restores the parameter defaults, DISABLED and the telemetry
divider, even when the test fails.
"""

import time

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

# Over LoRa the 1 Hz SEND_PKT polling overflows the radio queue and the Detumble packet arrives too late
pytestmark = pytest.mark.uart_only

detumbleManager = "ReferenceDeployment.detumbleManager"
startupManager = "ReferenceDeployment.startupManager"
telemetryDelay = "ReferenceDeployment.telemetryDelay"
DETUMBLE_PACKET_ID = 15
TLM_DIVIDER_DEFAULT = 29

DEFAULT_PARAMS = {
    "BDOT_MAX_THRESHOLD": 720.0,
    "DEADBAND_UPPER_THRESHOLD": 8.0,
    "DEADBAND_LOWER_THRESHOLD": 5.0,
    "TORQUE_DURATION": '{"seconds": 0, "useconds": 320000}',
    "COOLDOWN_DURATION": '{"seconds": 0, "useconds": 20000}',
}

# 1.5 s written the way a ground typo would: all of it in useconds
OVERLONG_DURATION = '{"seconds": 0, "useconds": 1500000}'


def _set_params(fprime_test_api: IntegrationTestAPI, **params) -> None:
    for name, value in params.items():
        proves_send_and_assert_command(
            fprime_test_api, f"{detumbleManager}.{name}_PRM_SET", [value]
        )


def _boot_count(fprime_test_api: IntegrationTestAPI) -> int:
    proves_send_and_assert_command(fprime_test_api, f"{startupManager}.GET_BOOT_COUNT")
    return (
        fprime_test_api.assert_event(f"{startupManager}.CurrentBootCount", timeout=5)
        .args[0]
        .val
    )


def _wait_for_channel(
    fprime_test_api: IntegrationTestAPI, channel: str, value: str, timeout: float
) -> None:
    """Pull the Detumble packet until `channel` reads `value`."""
    deadline = time.monotonic() + timeout
    seen = None
    while time.monotonic() < deadline:
        fprime_test_api.send_command(
            "CdhCore.tlmSend.SEND_PKT", [DETUMBLE_PACKET_ID, "REALTIME"]
        )
        time.sleep(1.0)
        for update in fprime_test_api.telemetry_history.retrieve():
            if update.template.get_full_name() == f"{detumbleManager}.{channel}":
                seen = str(update.get_val())
        if seen == value:
            return
    raise AssertionError(
        f"detumble {channel} {seen} after {timeout} s, expected {value}"
    )


def _restore_board(fprime_test_api: IntegrationTestAPI) -> None:
    """Run every restore step even if one fails, then raise the first failure."""
    steps = [
        lambda: proves_send_and_assert_command(
            fprime_test_api, f"{detumbleManager}.SET_MODE", ["DISABLED"]
        ),
        lambda: _set_params(fprime_test_api, **DEFAULT_PARAMS),
        lambda: proves_send_and_assert_command(
            fprime_test_api, f"{telemetryDelay}.DIVIDER_PRM_SET", [TLM_DIVIDER_DEFAULT]
        ),
    ]
    errors = []
    for step in steps:
        try:
            step()
        except Exception as error:  # noqa: BLE001 - every step must run
            errors.append(error)
    if errors:
        raise errors[0]


@pytest.fixture
def detumble_disabled(fprime_test_api: IntegrationTestAPI, start_gds):
    try:
        proves_send_and_assert_command(
            fprime_test_api, f"{detumbleManager}.SET_MODE", ["DISABLED"]
        )
        # The packetizer releases a requested packet on its next run; DIVIDER 0 runs it every second
        proves_send_and_assert_command(
            fprime_test_api, f"{telemetryDelay}.DIVIDER_PRM_SET", [0]
        )
        yield
    finally:
        _restore_board(fprime_test_api)


def test_01_overlong_useconds_run_without_reset(
    fprime_test_api: IntegrationTestAPI, detumble_disabled
):
    """{0, 1500000} durations run a full pulse and cooldown, and the board does not reboot."""
    boots_before = _boot_count(fprime_test_api)
    _set_params(
        fprime_test_api,
        TORQUE_DURATION=OVERLONG_DURATION,
        COOLDOWN_DURATION=OVERLONG_DURATION,
        DEADBAND_LOWER_THRESHOLD=0.0,
        DEADBAND_UPPER_THRESHOLD=0.0,
        BDOT_MAX_THRESHOLD=0.0,
    )
    proves_send_and_assert_command(
        fprime_test_api, f"{detumbleManager}.SET_MODE", ["AUTO"]
    )

    # The 1.5 s cooldown is read first, then the strategy is chosen and a 1.5 s pulse runs
    _wait_for_channel(fprime_test_api, "DetumbleStrategy", "HYSTERESIS", timeout=10)
    _wait_for_channel(fprime_test_api, "State", "ACTUATING_HYSTERESIS", timeout=10)
    _wait_for_channel(fprime_test_api, "State", "COOLDOWN", timeout=10)
    _wait_for_channel(fprime_test_api, "Mode", "AUTO", timeout=5)

    assert _boot_count(fprime_test_api) == boots_before, "the board rebooted"
