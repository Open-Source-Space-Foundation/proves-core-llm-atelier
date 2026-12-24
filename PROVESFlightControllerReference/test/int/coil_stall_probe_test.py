"""
coil_stall_probe_test.py:

Scratch-branch probe, not for merge. Holds one coil on, first by direct command
with detumble DISABLED and then through detumble AUTO, and watches whether the
1 Hz rate group keeps running.

Bench runs on 2026-12-24 reset the board about 47 s (the hardware watchdog
period) after a face 0 coil was driven. The watchdog is stroked on
rateGroup1Hz, so the question is whether that group stops while commands still
answer. Every 2 s for 60 s the probe sends GET_CURRENT_MODE (a command reply
that needs no rate group) and asks for the Health and HealthWarnings packets,
which carry rateGroup1Hz.RgMaxTime and RgCycleSlips, and for the Beacon packet,
whose channels the 1 Hz components write, and prints what came back.
"""

import time

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.requires_face, pytest.mark.uart_only]

drv2605Manager = "ReferenceDeployment.drv2605Face0Manager"
face0 = "ReferenceDeployment.face0LoadSwitch"
modeManager = "ReferenceDeployment.modeManager"
detumbleManager = "ReferenceDeployment.detumbleManager"
telemetryDelay = "ReferenceDeployment.telemetryDelay"
BEACON_PACKET_ID = 1
HEALTH_PACKET_ID = 2
HEALTH_WARNINGS_PACKET_ID = 3
# Rate group counters, which change only on a new maximum or a slip.
WATCHED = [
    "ReferenceDeployment.rateGroup1Hz.RgMaxTime",
    "ReferenceDeployment.rateGroup1Hz.RgCycleSlips",
    "ReferenceDeployment.rateGroup10Hz.RgMaxTime",
    "ReferenceDeployment.rateGroup50Hz.RgMaxTime",
    "ReferenceDeployment.rateGroup50Hz.RgCycleSlips",
]
# Components that rateGroup1Hz runs; their newest channel time is the liveness signal.
ONE_HZ_COMPONENTS = ("powerMonitor.", "modeManager.", "thermalManager.", "adcs.")
HOLD_SECONDS = 30
WATCH_AFTER_SECONDS = 20
FROZEN_SAMPLES = 3
SAMPLE_PERIOD_S = 2


def _sample(fprime_test_api: IntegrationTestAPI) -> dict:
    """Newest value of each watched counter, and the newest flight time of any
    channel written by a 1 Hz component."""
    newest = {}
    one_hz_time = None
    for update in fprime_test_api.telemetry_history.retrieve():
        name = update.template.get_full_name()
        if name in WATCHED:
            newest[name.split("ReferenceDeployment.")[-1]] = str(update.get_val())
        if any(part in name for part in ONE_HZ_COMPONENTS):
            stamp = update.get_time()
            if one_hz_time is None or stamp > one_hz_time:
                one_hz_time = stamp
    newest["one_hz_newest"] = str(one_hz_time)
    return newest


def _safe(fprime_test_api: IntegrationTestAPI, command: str, args=None) -> bool:
    try:
        proves_send_and_assert_command(fprime_test_api, command, args, retries=1)
        return True
    except AssertionError:
        print(f"PROBE {command} got no reply")
        return False


def _watch(fprime_test_api: IntegrationTestAPI, label: str, seconds: int) -> bool:
    """Sample every 2 s. Returns True when the 1 Hz channel time froze."""
    api = fprime_test_api
    started = time.monotonic()
    times = []
    while time.monotonic() - started < seconds:
        elapsed = round(time.monotonic() - started)
        for packet in (BEACON_PACKET_ID, HEALTH_PACKET_ID, HEALTH_WARNINGS_PACKET_ID):
            api.send_command("CdhCore.tlmSend.SEND_PKT", [packet, "REALTIME"])
        replied = _safe(api, f"{modeManager}.GET_CURRENT_MODE")
        sample = _sample(api)
        times.append(sample["one_hz_newest"])
        print(f"PROBE {label} t={elapsed:>2}s command_reply={replied} {sample}")
        if len(times) > FROZEN_SAMPLES and len(set(times[-FROZEN_SAMPLES - 1 :])) == 1:
            print(f"PROBE {label}: 1 Hz telemetry FROZE at t={elapsed}s")
            return True
        time.sleep(SAMPLE_PERIOD_S)
    return False


@pytest.fixture(autouse=True)
def face0_on_then_everything_off(fprime_test_api: IntegrationTestAPI, start_gds):
    api = fprime_test_api
    _safe(api, f"{detumbleManager}.SET_MODE", ["DISABLED"])
    _safe(api, f"{telemetryDelay}.DIVIDER_PRM_SET", [0])
    proves_send_and_assert_command(api, f"{face0}.TURN_ON")
    yield
    # Always leave detumble off, the coil stopped and the face unpowered.
    _safe(api, f"{detumbleManager}.SET_MODE", ["DISABLED"])
    _safe(api, f"{drv2605Manager}.STOP")
    _safe(api, f"{face0}.TURN_OFF")
    _safe(api, f"{telemetryDelay}.DIVIDER_PRM_SET", [29])


def test_01_direct_coil_hold(fprime_test_api: IntegrationTestAPI, start_gds):
    """Detumble DISABLED: hold the face 0 coil at 127 for up to 30 s."""
    api = fprime_test_api
    assert not _watch(api, "baseline", 10), "1 Hz telemetry frozen before any coil"
    proves_send_and_assert_command(api, f"{drv2605Manager}.START", ["127"])
    try:
        frozen = _watch(api, "hold", HOLD_SECONDS)
    finally:
        _safe(api, f"{drv2605Manager}.STOP")
    frozen = _watch(api, "after-stop", WATCH_AFTER_SECONDS) or frozen
    assert not frozen, "rateGroup1Hz stalled while the coil was held by direct command"


def test_02_detumble_auto_hold(fprime_test_api: IntegrationTestAPI, start_gds):
    """Detumble AUTO with every cycle forced into a 30 s hysteresis pulse."""
    api = fprime_test_api
    for name, value in (
        ("TORQUE_DURATION", '{"seconds": 30, "useconds": 0}'),
        ("COOLDOWN_DURATION", '{"seconds": 10, "useconds": 0}'),
        ("DEADBAND_LOWER_THRESHOLD", 0.0),
        ("DEADBAND_UPPER_THRESHOLD", 0.0),
        ("BDOT_MAX_THRESHOLD", 0.0),
    ):
        proves_send_and_assert_command(
            api, f"{detumbleManager}.{name}_PRM_SET", [value]
        )
    proves_send_and_assert_command(api, f"{detumbleManager}.SET_MODE", ["AUTO"])
    try:
        frozen = _watch(api, "auto", HOLD_SECONDS)
    finally:
        _safe(api, f"{detumbleManager}.SET_MODE", ["DISABLED"])
        for name, value in (
            ("BDOT_MAX_THRESHOLD", 720.0),
            ("DEADBAND_UPPER_THRESHOLD", 8.0),
            ("DEADBAND_LOWER_THRESHOLD", 5.0),
            ("TORQUE_DURATION", '{"seconds": 0, "useconds": 320000}'),
            ("COOLDOWN_DURATION", '{"seconds": 0, "useconds": 20000}'),
        ):
            _safe(api, f"{detumbleManager}.{name}_PRM_SET", [value])
    frozen = _watch(api, "after-auto", WATCH_AFTER_SECONDS) or frozen
    assert not frozen, "rateGroup1Hz stalled during a detumble AUTO pulse"
