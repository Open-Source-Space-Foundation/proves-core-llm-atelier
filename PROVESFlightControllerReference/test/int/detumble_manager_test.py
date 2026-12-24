"""
detumble_manager_test.py:

Bench tests that detumble turns its coils off. A torque pulse on the X faces
draws power that the system INA219 sees, so each test polls the power to see
the pulse start and to see it stop. Power readings come back as command
events, so the tests do not depend on telemetry downlink timing.

On a stationary bench the angular rate is near zero, so the tests set the
deadband and BDOT_MAX_THRESHOLD to 0, which makes every cycle a hysteresis
pulse on the X axis (X+ at +127, X- at -127). Teardown restores the parameter
defaults, DISABLED, NORMAL mode and face power off.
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
antennaDeployer = "ReferenceDeployment.antennaDeployer"
burnwire = "ReferenceDeployment.burnwire"
# X+ and X- coils: (load switch, coil driver)
X_FACES = [
    ("ReferenceDeployment.face0LoadSwitch", "ReferenceDeployment.drv2605Face0Manager"),
    ("ReferenceDeployment.face1LoadSwitch", "ReferenceDeployment.drv2605Face1Manager"),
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
POWER_POLL_S = 0.5
# Both X coils at full drive add about 1.6 W; more than this above baseline is another load
COIL_MAX_RISE_W = 2.5
STEADY_SPREAD_W = 0.05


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


def _check_interference(readings: list[float], baseline: float) -> None:
    assert readings[-1] <= baseline + COIL_MAX_RISE_W, (
        f"interference, not a coil: {readings} W vs baseline {baseline} W is more "
        f"than the X coils can draw (is the burnwire on?)"
    )


def _quiet_baseline(fprime_test_api: IntegrationTestAPI) -> float:
    """Stop any antenna deployment and burn, then wait for two matching power readings."""
    proves_send_and_assert_command(fprime_test_api, f"{antennaDeployer}.DEPLOY_STOP")
    proves_send_and_assert_command(fprime_test_api, f"{burnwire}.STOP_BURNWIRE")
    readings = [_get_power(fprime_test_api)]
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        time.sleep(POWER_POLL_S)
        readings.append(_get_power(fprime_test_api))
        if abs(readings[-1] - readings[-2]) <= STEADY_SPREAD_W:
            return readings[-1]
    raise AssertionError(f"power never settled for a baseline: {readings} W")


def _coil_on(power: float, baseline: float) -> bool:
    return power > baseline + COIL_ON_MARGIN_W


def _coil_off(power: float, baseline: float) -> bool:
    return power < baseline + COIL_OFF_MARGIN_W


def _wait_for_power(
    fprime_test_api: IntegrationTestAPI, condition, baseline: float, timeout: float
) -> list[float]:
    """Poll the power until `condition(power, baseline)` holds; return every reading."""
    readings = []
    deadline = time.monotonic() + timeout
    while True:
        readings.append(_get_power(fprime_test_api))
        _check_interference(readings, baseline)
        if condition(readings[-1], baseline):
            return readings
        if time.monotonic() >= deadline:
            raise AssertionError(
                f"power never met {condition.__name__} within {timeout} s: "
                f"{readings} W vs baseline {baseline} W"
            )
        time.sleep(POWER_POLL_S)


def _assert_power_stays_off(
    fprime_test_api: IntegrationTestAPI, baseline: float, duration: float, when: str
) -> None:
    readings = []
    deadline = time.monotonic() + duration
    while time.monotonic() < deadline:
        readings.append(_get_power(fprime_test_api))
        _check_interference(readings, baseline)
        assert _coil_off(readings[-1], baseline), (
            f"coil on {when}: {readings} W vs baseline {baseline} W"
        )
        time.sleep(POWER_POLL_S)


def _faces(fprime_test_api: IntegrationTestAPI, command: str, load_switches) -> None:
    for load_switch in load_switches:
        proves_send_and_assert_command(fprime_test_api, f"{load_switch}.{command}")


def _power_working_x_faces(fprime_test_api: IntegrationTestAPI) -> list[str]:
    """Power each X face and keep it on only if its coil driver initializes.

    A powered face whose devices do not answer slows every 1 Hz cycle until the
    health check resets the board; a separate dead-face test guards that. These
    tests are about the coils, so they leave such a face off.
    """
    working = []
    for load_switch, driver in X_FACES:
        proves_send_and_assert_command(fprime_test_api, f"{load_switch}.TURN_ON")
        time.sleep(1.5)  # the DRV2605 is ready 1 s after its face powers on
        # START 0 initializes the driver and drives nothing; it fails if the driver does not answer
        try:
            fprime_test_api.send_and_assert_command(f"{driver}.START", [0], timeout=3)
            working.append(load_switch)
        except AssertionError:
            proves_send_and_assert_command(fprime_test_api, f"{load_switch}.TURN_OFF")
    assert working, (
        "no X face coil driver initialized on this board; cannot test the coils"
    )
    return working


def _start_pulse(
    fprime_test_api: IntegrationTestAPI, cooldown_s: int, baseline: float
) -> None:
    proves_send_and_assert_command(
        fprime_test_api, f"{detumbleManager}.SET_MODE", ["AUTO"]
    )
    # The first pulse follows a full COOLDOWN
    _wait_for_power(fprime_test_api, _coil_on, baseline, timeout=cooldown_s + 5)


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
        lambda: _exit_safe_mode_if_needed(fprime_test_api),
        lambda: _faces(fprime_test_api, "TURN_OFF", [ls for ls, _ in X_FACES]),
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
    """Power the working X faces with detumble off and measure the baseline power.

    Yields the baseline, the powered faces and a history of MagnetorquerStopFailed events. The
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
        faces = _power_working_x_faces(fprime_test_api)
        baseline = _quiet_baseline(fprime_test_api)
        yield baseline, stop_failures, faces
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
    baseline, stop_failures, faces = bench
    _force_hysteresis(fprime_test_api, (8, 0), (20, 0))
    _start_pulse(fprime_test_api, cooldown_s=20, baseline=baseline)
    started = time.monotonic()

    # The pulse lasts 8 s; COOLDOWN then keeps the coils off for 20 s
    _wait_for_power(fprime_test_api, _coil_off, baseline, timeout=12)
    assert time.monotonic() - started > 5, "the pulse ended well before TORQUE_DURATION"
    _assert_power_stays_off(fprime_test_api, baseline, 5, "during COOLDOWN")
    _assert_no_stop_failure(stop_failures)


def test_02_disable_mid_pulse_turns_coils_off(
    fprime_test_api: IntegrationTestAPI, bench
):
    """SET_MODE DISABLED during a pulse turns the coils off at once."""
    baseline, stop_failures, faces = bench
    _force_hysteresis(fprime_test_api, (30, 0), (1, 0))
    _start_pulse(fprime_test_api, cooldown_s=1, baseline=baseline)

    proves_send_and_assert_command(
        fprime_test_api, f"{detumbleManager}.SET_MODE", ["DISABLED"]
    )
    _wait_for_power(fprime_test_api, _coil_off, baseline, timeout=3)
    _assert_power_stays_off(fprime_test_api, baseline, 3, "after DISABLED")
    _assert_no_stop_failure(stop_failures)


def test_03_safe_mode_mid_pulse_disables_detumble(
    fprime_test_api: IntegrationTestAPI, bench
):
    """Safe mode during a pulse disables detumble without a false stop failure.

    Safe mode cuts power to every face, which stops the coils whatever detumble
    does. To show detumble itself was disabled, the test shortens the pulse and
    re-powers the faces after safe mode: a detumble left in AUTO would finish
    that pulse, cool down for 1 s and start a new one, which the power shows.
    Safe mode also turns off faces 2 to 5 and the payload, and EXIT_SAFE_MODE
    turns none of them back on.
    """
    baseline, stop_failures, faces = bench
    _force_hysteresis(fprime_test_api, (30, 0), (1, 0))
    _start_pulse(fprime_test_api, cooldown_s=1, baseline=baseline)

    proves_send_and_assert_command(
        fprime_test_api,
        f"{modeManager}.FORCE_SAFE_MODE",
        events=[f"{modeManager}.EnteringSafeMode"],
    )
    proves_send_and_assert_command(
        fprime_test_api,
        f"{modeManager}.EXIT_SAFE_MODE",
        events=[f"{modeManager}.ExitingSafeMode"],
    )
    _set_params(fprime_test_api, TORQUE_DURATION=_time_interval(1, 0))
    _faces(fprime_test_api, "TURN_ON", faces)
    _assert_power_stays_off(fprime_test_api, baseline, 10, "after safe mode")
    _assert_no_stop_failure(stop_failures)
