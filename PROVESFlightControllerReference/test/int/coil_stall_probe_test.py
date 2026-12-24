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
DETUMBLE_PACKET_ID = 15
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
WATCH_AFTER_SECONDS = 50
SAMPLE_PERIOD_S = 2


def _sample(fprime_test_api: IntegrationTestAPI) -> dict:
    """How much telemetry has arrived so far, and the watched counters' newest values.

    tlmSend.Run is driven from rateGroup1Hz through telemetryDelay, so a packet
    asked for with SEND_PKT only comes down if the 1 Hz group is still cycling.
    The count of telemetry updates in the history growing is the liveness signal.
    """
    newest = {}
    updates = fprime_test_api.telemetry_history.retrieve()
    for update in updates:
        name = update.template.get_full_name()
        if name in WATCHED:
            newest[name.split("ReferenceDeployment.")[-1]] = str(update.get_val())
    newest["tlm_updates"] = len(updates)
    return newest


def _safe(fprime_test_api: IntegrationTestAPI, command: str, args=None) -> bool:
    try:
        proves_send_and_assert_command(fprime_test_api, command, args, retries=1)
        return True
    except AssertionError:
        print(f"PROBE {command} got no reply")
        return False


def _watch(fprime_test_api: IntegrationTestAPI, label: str, seconds: int) -> list:
    """Sample every 2 s; returns the telemetry update count at each sample."""
    api = fprime_test_api
    started = time.monotonic()
    counts = []
    packets = (DETUMBLE_PACKET_ID, BEACON_PACKET_ID, HEALTH_PACKET_ID)
    while time.monotonic() - started < seconds:
        elapsed = round(time.monotonic() - started)
        # One packet per sample, as detumble_manager_test does, so no command burst.
        api.send_command(
            "CdhCore.tlmSend.SEND_PKT",
            [packets[len(counts) % len(packets)], "REALTIME"],
        )
        time.sleep(1.0)
        replied = _safe(api, f"{modeManager}.GET_CURRENT_MODE")
        sample = _sample(api)
        counts.append(sample["tlm_updates"])
        print(f"PROBE {label} t={elapsed:>2}s command_reply={replied} {sample}")
        time.sleep(max(0.0, SAMPLE_PERIOD_S - 1.0))
    grew = counts[-1] - counts[0] if counts else 0
    print(f"PROBE {label}: telemetry updates grew by {grew} over {len(counts)} samples")
    return counts


def _stalled(counts: list) -> bool:
    """True when no telemetry arrived over the last four samples."""
    return len(counts) >= 4 and counts[-1] == counts[-4]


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
    """Detumble DISABLED: hold the face 0 coil at 127 for 30 s, then watch 50 s
    so that a watchdog reset (about 47 s after a stall) lands inside the test."""
    api = fprime_test_api
    baseline = _watch(api, "baseline", 12)
    proves_send_and_assert_command(api, f"{drv2605Manager}.START", ["127"])
    try:
        hold = _watch(api, "hold", HOLD_SECONDS)
    finally:
        _safe(api, f"{drv2605Manager}.STOP")
    after = _watch(api, "after-stop", WATCH_AFTER_SECONDS)
    assert baseline[-1] > baseline[0], (
        "no telemetry in the baseline: probe cannot judge"
    )
    assert not _stalled(hold), (
        "telemetry stopped while the coil was held by direct command"
    )
    assert not _stalled(after), "telemetry stopped after the direct coil hold"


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
    baseline = _watch(api, "baseline", 12)
    proves_send_and_assert_command(api, f"{detumbleManager}.SET_MODE", ["AUTO"])
    try:
        hold = _watch(api, "auto", HOLD_SECONDS)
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
    after = _watch(api, "after-auto", WATCH_AFTER_SECONDS)
    assert baseline[-1] > baseline[0], (
        "no telemetry in the baseline: probe cannot judge"
    )
    assert not _stalled(hold), "telemetry stopped during a detumble AUTO pulse"
    assert not _stalled(after), "telemetry stopped after the detumble AUTO pulse"
