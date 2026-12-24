"""
detumble_manager_test.py:

Bench tests that detumble turns its coils off. A torque pulse on the X faces
draws power that the system INA219 sees, so each test reads the power while the
pulse runs and again after detumble should have stopped it.

On a stationary bench the angular rate is near zero, so the tests set the
deadband and BDOT_MAX_THRESHOLD to 0, which makes every cycle a hysteresis
pulse on the X axis (X+ at +127, X- at -127). Teardown restores the parameter
defaults, DISABLED, NORMAL mode, the telemetry divider and face power off.
"""

import time
from datetime import datetime

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.models.serialize.time_type import TimeType
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

# The power margins assume a quiet bus; a LoRa transmit burst would land in the reading
pytestmark = [pytest.mark.requires_face, pytest.mark.uart_only]

detumbleManager = "ReferenceDeployment.detumbleManager"
modeManager = "ReferenceDeployment.modeManager"
ina219SysManager = "ReferenceDeployment.ina219SysManager"
telemetryDelay = "ReferenceDeployment.telemetryDelay"
DETUMBLE_PACKET_ID = 15
TLM_DIVIDER_DEFAULT = 29
X_FACE_LOAD_SWITCHES = [
    "ReferenceDeployment.face0LoadSwitch",
    "ReferenceDeployment.face1LoadSwitch",
]

DEFAULT_PARAMS = {
    "BDOT_MAX_THRESHOLD": 720.0,
    "DEADBAND_UPPER_THRESHOLD": 8.0,
    "DEADBAND_LOWER_THRESHOLD": 5.0,
    "TORQUE_DURATION": '{"seconds": 0, "useconds": 320000}',
    "COOLDOWN_DURATION": '{"seconds": 0, "useconds": 20000}',
}

# drv2605_test.py sees more than 0.3 W from one coil at full drive
COIL_ON_MARGIN_W = 0.3
COIL_OFF_MARGIN_W = 0.15


def _time_interval(seconds: int, useconds: int) -> str:
    return f'{{"seconds": {seconds}, "useconds": {useconds}}}'


def _set_params(fprime_test_api: IntegrationTestAPI, **params) -> None:
    for name, value in params.items():
        proves_send_and_assert_command(
            fprime_test_api, f"{detumbleManager}.{name}_PRM_SET", [value]
        )


def _force_hysteresis(
    fprime_test_api: IntegrationTestAPI,
    torque: tuple[int, int],
    cooldown: tuple[int, int],
) -> None:
    """Make every angular rate, even a stationary bench's, start a hysteresis pulse."""
    _set_params(
        fprime_test_api,
        TORQUE_DURATION=_time_interval(*torque),
        COOLDOWN_DURATION=_time_interval(*cooldown),
        DEADBAND_LOWER_THRESHOLD=0.0,
        DEADBAND_UPPER_THRESHOLD=0.0,
        BDOT_MAX_THRESHOLD=0.0,
    )


def _get_power(fprime_test_api: IntegrationTestAPI) -> float:
    start: TimeType = TimeType().set_datetime(
        datetime.now(), time_base=TimeType.TimeBase("TB_DONT_CARE")
    )
    proves_send_and_assert_command(fprime_test_api, f"{ina219SysManager}.GetPower")
    return (
        fprime_test_api.assert_event(
            f"{ina219SysManager}.PowerReading", start=start, timeout=5
        )
        .args[0]
        .val
    )


def _faces(fprime_test_api: IntegrationTestAPI, command: str) -> None:
    for load_switch in X_FACE_LOAD_SWITCHES:
        proves_send_and_assert_command(fprime_test_api, f"{load_switch}.{command}")


def _wait_for_channel(
    fprime_test_api: IntegrationTestAPI, channel: str, value: str, timeout: float
) -> None:
    """Pull the Detumble packet until `channel` reads `value`.

    DetumbleStarted is throttled until a DetumbleCompleted, so it can stay silent
    for a whole boot; the Detumble packet cannot. The newest update of the
    channel in the history is its current value.
    """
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


def _wait_for_state(
    fprime_test_api: IntegrationTestAPI, state: str, timeout: float, baseline: float
) -> None:
    """Wait for `state`; if it never comes, read the power so the log says whether a coil is on."""
    try:
        _wait_for_channel(fprime_test_api, "State", state, timeout=timeout)
    except AssertionError as error:
        power = _get_power(fprime_test_api)
        raise AssertionError(
            f"{error}; power {power} W vs baseline {baseline} W"
        ) from error


def _start_pulse(
    fprime_test_api: IntegrationTestAPI, cooldown_s: int, baseline: float
) -> None:
    proves_send_and_assert_command(
        fprime_test_api, f"{detumbleManager}.SET_MODE", ["AUTO"]
    )
    _wait_for_state(
        fprime_test_api,
        "ACTUATING_HYSTERESIS",
        timeout=cooldown_s + 5,
        baseline=baseline,
    )


def _assert_coils_on(fprime_test_api: IntegrationTestAPI, baseline: float) -> None:
    during = _get_power(fprime_test_api)
    assert during > baseline + COIL_ON_MARGIN_W, (
        f"coils did not draw power during the pulse: {during} W vs baseline {baseline} W"
    )


def _assert_coils_off(
    fprime_test_api: IntegrationTestAPI, baseline: float, when: str
) -> None:
    after = _get_power(fprime_test_api)
    assert after < baseline + COIL_OFF_MARGIN_W, (
        f"coils still on {when}: {after} W vs baseline {baseline} W"
    )


def _exit_safe_mode_if_needed(fprime_test_api: IntegrationTestAPI) -> None:
    proves_send_and_assert_command(fprime_test_api, f"{modeManager}.GET_CURRENT_MODE")
    mode = fprime_test_api.assert_event(f"{modeManager}.CurrentModeReading", timeout=5)
    if mode.args[0].val == "SAFE_MODE":
        proves_send_and_assert_command(
            fprime_test_api,
            f"{modeManager}.EXIT_SAFE_MODE",
            events=[f"{modeManager}.ExitingSafeMode"],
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
        lambda: _exit_safe_mode_if_needed(fprime_test_api),
        lambda: _faces(fprime_test_api, "TURN_OFF"),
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
def bench(fprime_test_api: IntegrationTestAPI, start_gds):
    """Power the X faces with detumble off and measure the baseline power.

    Yields the baseline and a history of MagnetorquerStopFailed events. The
    command helpers clear the main histories before every send, so the stop
    failures are kept in a subhistory, which clear_histories leaves alone.
    """
    stop_failures = fprime_test_api.get_event_subhistory(
        fprime_test_api.get_event_pred(f"{detumbleManager}.MagnetorquerStopFailed")
    )
    try:
        proves_send_and_assert_command(
            fprime_test_api, f"{detumbleManager}.SET_MODE", ["DISABLED"]
        )
        # The packetizer releases a requested packet on its next run; DIVIDER 0 runs it every second
        proves_send_and_assert_command(
            fprime_test_api, f"{telemetryDelay}.DIVIDER_PRM_SET", [0]
        )
        _faces(fprime_test_api, "TURN_ON")
        time.sleep(1.5)  # the DRV2605 is ready 1 s after its face powers on
        baseline = _get_power(fprime_test_api)
        yield baseline, stop_failures
    finally:
        fprime_test_api.remove_event_subhistory(stop_failures)
        _restore_board(fprime_test_api)


def _assert_no_stop_failure(stop_failures) -> None:
    failures = stop_failures.retrieve()
    assert not failures, f"MagnetorquerStopFailed: {[str(f) for f in failures]}"


def test_01_pulse_ends_after_torque_duration(
    fprime_test_api: IntegrationTestAPI, bench
):
    """A pulse stops by itself after TORQUE_DURATION and stays off through COOLDOWN."""
    baseline, stop_failures = bench
    _force_hysteresis(fprime_test_api, (8, 0), (10, 0))
    _start_pulse(fprime_test_api, cooldown_s=10, baseline=baseline)

    _assert_coils_on(fprime_test_api, baseline)
    # Fails as a timing fault, not a coil fault, if the reading came after the pulse
    _wait_for_state(
        fprime_test_api, "ACTUATING_HYSTERESIS", timeout=2, baseline=baseline
    )

    _wait_for_state(fprime_test_api, "COOLDOWN", baseline=baseline, timeout=10)
    _assert_coils_off(fprime_test_api, baseline, "after TORQUE_DURATION")
    _assert_no_stop_failure(stop_failures)


def test_02_disable_mid_pulse_turns_coils_off(
    fprime_test_api: IntegrationTestAPI, bench
):
    """SET_MODE DISABLED during a pulse turns the coils off at once."""
    baseline, stop_failures = bench
    _force_hysteresis(fprime_test_api, (30, 0), (1, 0))
    _start_pulse(fprime_test_api, cooldown_s=1, baseline=baseline)
    _assert_coils_on(fprime_test_api, baseline)

    proves_send_and_assert_command(
        fprime_test_api, f"{detumbleManager}.SET_MODE", ["DISABLED"]
    )
    _wait_for_state(fprime_test_api, "COOLDOWN", baseline=baseline, timeout=5)
    _assert_coils_off(fprime_test_api, baseline, "after DISABLED")
    _assert_no_stop_failure(stop_failures)


def test_03_safe_mode_mid_pulse_stops_coils_cleanly(
    fprime_test_api: IntegrationTestAPI, bench
):
    """Safe mode during a pulse disables detumble without a false stop failure.

    Safe mode cuts power to every face, which stops the coils whatever detumble
    does, so the checks that matter are the Mode channel and the stop failures.
    Safe mode also turns off faces 2 to 5 and the payload, and EXIT_SAFE_MODE
    turns none of them back on.
    """
    baseline, stop_failures = bench
    _force_hysteresis(fprime_test_api, (30, 0), (1, 0))
    _start_pulse(fprime_test_api, cooldown_s=1, baseline=baseline)
    _assert_coils_on(fprime_test_api, baseline)

    proves_send_and_assert_command(
        fprime_test_api,
        f"{modeManager}.FORCE_SAFE_MODE",
        events=[f"{modeManager}.EnteringSafeMode"],
    )
    _wait_for_channel(fprime_test_api, "Mode", "DISABLED", timeout=5)
    _wait_for_state(fprime_test_api, "COOLDOWN", baseline=baseline, timeout=5)

    proves_send_and_assert_command(
        fprime_test_api,
        f"{modeManager}.EXIT_SAFE_MODE",
        events=[f"{modeManager}.ExitingSafeMode"],
    )
    _faces(fprime_test_api, "TURN_ON")
    time.sleep(1.5)
    _wait_for_channel(fprime_test_api, "Mode", "DISABLED", timeout=5)
    _assert_coils_off(fprime_test_api, baseline, "after safe mode")
    _assert_no_stop_failure(stop_failures)
