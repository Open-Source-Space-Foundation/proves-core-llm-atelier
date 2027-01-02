"""
mode_manager_test.py:

Integration tests for the ModeManager component (Normal <-> Safe mode transitions).

SafeModeReason Test Coverage:
| Reason           | Value | Test                     | Status                                   |
|------------------|-------|--------------------------|------------------------------------------|
| NONE             | 0     | test_safe_01, 03         | Automated                                |
| LOW_BATTERY      | 1     | test_safe_12, 13         | Automated (live INA219 threshold shift)  |
| SYSTEM_FAULT     | 2     | fault_reboot_test.py     | Automated                                |
| GROUND_COMMAND   | 3     | test_safe_02, 04, 10, 15 | Automated (10: slow, reboot)             |
| EXTERNAL_REQUEST | 4     | N/A                      | Internal port only                       |
| LORA             | 5     | N/A                      | Internal port only                       |
| COMMAND_LOSS     | 6     | test_safe_09             | Automated (slow, reboot)                 |
| BATTERY_UNKNOWN  | 7     | test_safe_16             | Automated (native_sim only)              |

Retired manual stubs (permanently skipped, superseded by automated tests):
- test_safe_05/06 (voltage control) -> test_safe_12 + ModeManagerTester UTs
- test_safe_07 (unintended reboot)  -> fault_reboot_test.py
- test_safe_08 (clean reboot)       -> reset_manager_test.py

test_safe_16 fails the INA219 reads on native_sim to drive BATTERY_UNKNOWN and the ground override.

Note on LoRa resend verification: _trigger_param delegates to
common.send_command_preserving_history, which verifies resends using
apidManager.UnexpectedSequenceCount. sequences/startup.seq:1 filters that event
on LoRa (ID 570462208), so bench runs rely on format_filesystem removing
/seq/startup.bin beforehand; if startup.bin is active, a LoRa resend fails loudly.

SafeModeReason enum values: NONE=0, LOW_BATTERY=1, SYSTEM_FAULT=2, GROUND_COMMAND=3, EXTERNAL_REQUEST=4, LORA=5, COMMAND_LOSS=6, BATTERY_UNKNOWN=7
Mode enum values: SAFE_MODE=1, NORMAL=2
"""

import json
import logging
import os
import time
from datetime import datetime, timezone
from pathlib import Path

import pytest
from common import (
    MODE_MANAGER,
    MODE_NORMAL,
    MODE_SAFE_MODE,
    ensure_normal_mode,
    get_current_mode,
    get_safe_mode_reason,
    proves_send_and_assert_command,
    reset_and_await_boot,
    send_command_preserving_history,
)
from fprime_gds.common.data_types.event_data import EventData
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

logger = logging.getLogger(__name__)

component = MODE_MANAGER

# Voltage thresholds (must match ModeManager.fpp constants)
SAFE_MODE_ENTRY_VOLTAGE = 6.7  # Volts - threshold for entering safe mode from NORMAL
SAFE_MODE_RECOVERY_VOLTAGE = 8.0  # Volts - threshold for auto-recovery from safe mode
SAFE_MODE_DEBOUNCE_SECONDS = 10  # Consecutive seconds for safe mode transitions

# SafeModeReason enum values (must match ModeManager.fpp)
SAFE_MODE_REASON_NONE = "NONE"
SAFE_MODE_REASON_LOW_BATTERY = "LOW_BATTERY"
SAFE_MODE_REASON_SYSTEM_FAULT = "SYSTEM_FAULT"
SAFE_MODE_REASON_GROUND_COMMAND = "GROUND_COMMAND"
SAFE_MODE_REASON_EXTERNAL_REQUEST = "EXTERNAL_REQUEST"
SAFE_MODE_REASON_LORA = "LORA"
SAFE_MODE_REASON_COMMAND_LOSS = "COMMAND_LOSS"
SAFE_MODE_REASON_BATTERY_UNKNOWN = "BATTERY_UNKNOWN"

# COMM_LOSS_TIME default value in days (matches ModeManager.fpp: 3*60*60*24 seconds)
COMM_LOSS_TIME_DAYS = 3

_rtc_manager = "ReferenceDeployment.rtcManager"
_startup_manager = "ReferenceDeployment.startupManager"
_watchdog = "ReferenceDeployment.watchdog"
_cmd_seq = "ReferenceDeployment.cmdSeq"
_file_manager = "FileHandling.fileManager"
_detumble_manager = "ReferenceDeployment.detumbleManager"

STARTUP_SEQUENCE = Path(__file__).parents[3] / "sequences" / "startup.seq"
STARTUP_SEQUENCE_ON_BOARD = "/seq/startup.bin"
# Waits past T+45 min, where the old startup sequence sent EXIT_SAFE_MODE, and T+50 min,
# where it sets detumble to AUTO.
STARTUP_SEQUENCE_DETUMBLE_AUTO_WAIT_S = 51 * 60

FACE_LOAD_SWITCHES = [
    f"ReferenceDeployment.face{n}LoadSwitch" for n in (0, 1, 2, 3, 4, 5)
]
PAYLOAD_LOAD_SWITCHES = [
    "ReferenceDeployment.payloadPowerLoadSwitch",
    "ReferenceDeployment.payloadBatteryLoadSwitch",
]


@pytest.fixture(autouse=True)
def setup_and_teardown(fprime_test_api: IntegrationTestAPI, start_gds):
    """Ensure clean NORMAL state before and after each test."""
    current_mode = get_current_mode(fprime_test_api)
    if current_mode == MODE_SAFE_MODE:
        reason = get_safe_mode_reason(fprime_test_api)
        logger.info(f"Setup: exiting SAFE_MODE (reason={reason}) to NORMAL")
        try:
            ensure_normal_mode(fprime_test_api)
        except Exception as e:
            pytest.fail(
                f"Setup failed: Cannot exit safe mode (reason: {reason}). Error: {e}"
            )

    fprime_test_api.clear_histories()
    final_mode = get_current_mode(fprime_test_api)
    if final_mode != MODE_NORMAL:
        pytest.fail(f"Setup failed: Expected NORMAL mode, got {final_mode}")

    yield

    try:
        ensure_normal_mode(fprime_test_api)
    except Exception as e:
        logger.warning(f"Teardown: Could not return to NORMAL state: {e}")


# ==============================================================================
# SafeModeReason Tests
# ==============================================================================


def test_safe_01_initial_safe_mode_reason_is_none(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """Verify CurrentSafeModeReason is NONE when in NORMAL mode."""
    mode = get_current_mode(fprime_test_api)
    if mode != MODE_NORMAL:
        pytest.skip("Not in NORMAL mode - cannot verify initial reason")

    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_NONE in str(reason).upper(), (
        f"Safe mode reason should be NONE, got {reason}"
    )


def test_safe_02_ground_command_sets_reason(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """Verify FORCE_SAFE_MODE sets reason to GROUND_COMMAND and logs EnteringSafeMode."""
    mode = get_current_mode(fprime_test_api)
    if mode != MODE_NORMAL:
        pytest.fail(
            f"Test precondition failed: Must start in NORMAL mode, "
            f"currently in mode {mode}"
        )

    fprime_test_api.clear_histories()
    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.FORCE_SAFE_MODE",
        events=[f"{component}.ManualSafeModeEntry"],
    )
    time.sleep(2)

    events = fprime_test_api.get_event_test_history()
    entering_events = [
        e for e in events if "EnteringSafeMode" in str(e.get_template().get_name())
    ]
    assert len(entering_events) > 0, "Should have EnteringSafeMode event"
    assert "Ground command" in entering_events[-1].get_display_text(), (
        "EnteringSafeMode reason should mention Ground command"
    )

    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_GROUND_COMMAND in str(reason).upper(), (
        f"Safe mode reason should be GROUND_COMMAND, got {reason}"
    )


def test_safe_03_exit_clears_reason(fprime_test_api: IntegrationTestAPI, start_gds):
    """Verify EXIT_SAFE_MODE clears the safe mode reason to NONE."""
    proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")
    time.sleep(2)

    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE"

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.EXIT_SAFE_MODE",
        events=[f"{component}.ExitingSafeMode"],
    )
    time.sleep(2)

    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_NONE in str(reason).upper(), (
        f"Safe mode reason should be NONE after exit, got {reason}"
    )


def test_safe_04_no_auto_recovery_for_ground_command(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """Verify safe mode entered via GROUND_COMMAND does not auto-recover on healthy voltage."""
    proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")
    time.sleep(2)

    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE"

    fprime_test_api.clear_histories()
    logger.info(
        f"Waiting {SAFE_MODE_DEBOUNCE_SECONDS + 3} seconds to verify no auto-recovery..."
    )
    time.sleep(SAFE_MODE_DEBOUNCE_SECONDS + 3)

    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, (
        "Should still be in SAFE_MODE (no auto-recovery for GROUND_COMMAND reason)"
    )

    events = fprime_test_api.get_event_test_history()
    auto_exit_events = [
        e for e in events if "AutoSafeModeExit" in str(e.get_template().get_name())
    ]
    assert len(auto_exit_events) == 0, (
        "Should NOT have AutoSafeModeExit event for GROUND_COMMAND reason"
    )


def _set_rtc_time(fprime_test_api: IntegrationTestAPI, dt: datetime):
    """Set the RTC to a specific datetime."""
    time_data = dict(
        Year=dt.year,
        Month=dt.month,
        Day=dt.day,
        Hour=dt.hour,
        Minute=dt.minute,
        Second=dt.second,
    )
    proves_send_and_assert_command(
        fprime_test_api,
        f"{_rtc_manager}.TIME_SET",
        [json.dumps(time_data)],
    )


def _get_boot_count(fprime_test_api: IntegrationTestAPI) -> int:
    """Get current boot count via startupManager command."""
    fprime_test_api.clear_histories()
    proves_send_and_assert_command(
        fprime_test_api, f"{_startup_manager}.GET_BOOT_COUNT"
    )
    result: EventData = fprime_test_api.assert_event(
        f"{_startup_manager}.CurrentBootCount", timeout=3
    )
    return result.args[0].val


# ==============================================================================
# Automated Tests - Require Reboot / Sequences
# ==============================================================================


@pytest.mark.slow
@pytest.mark.uart_only(reason="Requires reboot and GDS reconnect")
@pytest.mark.requires_watchdog_jumper
def test_safe_09_command_loss_triggers_safe_mode_and_reboot(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """Verify command loss triggers safe mode with COMMAND_LOSS and watchdog reboot."""
    proves_send_and_assert_command(fprime_test_api, f"{_watchdog}.START_WATCHDOG")
    initial_boot_count = _get_boot_count(fprime_test_api)
    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.COMM_LOSS_TIME_PRM_SET",
        ['{"seconds": 1, "useconds": 0}'],
    )

    fprime_test_api.assert_event(f"{component}.CommandLossDetected", timeout=5)
    entering_event = fprime_test_api.assert_event(
        f"{component}.EnteringSafeMode", timeout=10
    )
    assert "contact" in entering_event.get_display_text().lower(), (
        "EnteringSafeMode should mention loss of contact"
    )

    logger.info("Waiting for hardware reboot triggered by watchdog stop (~60s)...")
    time.sleep(60.0)

    final_boot_count = _get_boot_count(fprime_test_api)
    assert final_boot_count == initial_boot_count + 1, (
        f"Boot count should increment by 1 after command loss reboot. "
        f"Before: {initial_boot_count}, After: {final_boot_count}"
    )

    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE after command loss reboot"

    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_COMMAND_LOSS in str(reason).upper(), (
        f"Safe mode reason should be COMMAND_LOSS after command loss reboot, got {reason}"
    )

    _set_rtc_time(fprime_test_api, datetime.now(timezone.utc))


@pytest.mark.slow
@pytest.mark.uart_only(reason="Requires reboot and GDS reconnect")
def test_safe_10_ground_safe_mode_survives_reboot_and_startup_sequence(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """Ground-commanded safe mode stays latched through reboot and startup sequence."""
    fprime_test_api.send_command(f"{_file_manager}.CreateDirectory", ["/seq"])
    assert fprime_test_api.uplink_sequence_and_await_completion(
        str(STARTUP_SEQUENCE), STARTUP_SEQUENCE_ON_BOARD, timeout=60
    )
    try:
        proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")

        reset_and_await_boot(fprime_test_api, "WARM_RESET", timeout=15)
        fprime_test_api.assert_event(
            f"{_cmd_seq}.CS_SequenceLoaded", [STARTUP_SEQUENCE_ON_BOARD], timeout=15
        )

        time.sleep(STARTUP_SEQUENCE_DETUMBLE_AUTO_WAIT_S)

        # Detumble refuses AUTO in safe mode, which shows the sequence ran to T+50 min.
        fprime_test_api.assert_event(
            f"{_detumble_manager}.EnableFailedSafeMode", timeout=0
        )
        assert get_current_mode(fprime_test_api) == MODE_SAFE_MODE, (
            "Safe mode did not survive the reboot and the startup sequence"
        )
        reason = get_safe_mode_reason(fprime_test_api)
        assert SAFE_MODE_REASON_GROUND_COMMAND in str(reason).upper(), (
            f"Safe mode reason should stay GROUND_COMMAND, got {reason}"
        )
    finally:
        fprime_test_api.send_command(f"{_cmd_seq}.CS_CANCEL")
        fprime_test_api.send_command(
            f"{_file_manager}.RemoveFile", [STARTUP_SEQUENCE_ON_BOARD, True]
        )


@pytest.mark.uart_only(
    reason="Uplinks a sequence file, which the radio pass does not do"
)
def test_safe_11_exit_safe_mode_in_normal_does_not_abort_a_sequence(
    fprime_test_api: IntegrationTestAPI, start_gds, tmp_path: Path
):
    """A stored sequence sending EXIT_SAFE_MODE in NORMAL runs to completion."""
    sequence = tmp_path / "exit_in_normal.seq"
    sequence.write_text(
        f"R00:00:00 {component}.EXIT_SAFE_MODE\n"
        f"R00:00:01 {component}.GET_CURRENT_MODE\n"
    )
    on_board = "/seq/exit_in_normal.bin"
    fprime_test_api.send_command(f"{_file_manager}.CreateDirectory", ["/seq"])
    assert fprime_test_api.uplink_sequence_and_await_completion(
        str(sequence), on_board, timeout=30
    )
    try:
        proves_send_and_assert_command(
            fprime_test_api, f"{_cmd_seq}.CS_RUN", [on_board, "NO_BLOCK"]
        )
        fprime_test_api.assert_event(
            f"{_cmd_seq}.CS_SequenceComplete", [on_board], timeout=10
        )
        assert get_current_mode(fprime_test_api) == MODE_NORMAL
    finally:
        fprime_test_api.send_command(f"{_file_manager}.RemoveFile", [on_board, True])


# ==============================================================================
# Live-voltage and parameter-guard tests (default bench run: no jumper, no reboot)
# ==============================================================================

_PARAM_DEFAULTS = {
    "SafeModeEntryVoltage": str(SAFE_MODE_ENTRY_VOLTAGE),
    "SafeModeRecoveryVoltage": str(SAFE_MODE_RECOVERY_VOLTAGE),
    "SafeModeDebounceSeconds": str(SAFE_MODE_DEBOUNCE_SECONDS),
    "COMM_LOSS_TIME": json.dumps(
        {"seconds": COMM_LOSS_TIME_DAYS * 24 * 3600, "useconds": 0}
    ),
}


def _set_param(fprime_test_api: IntegrationTestAPI, name: str, value: str):
    """Set a ModeManager parameter, retrying on a lost ack (clears the histories)."""
    proves_send_and_assert_command(
        fprime_test_api, f"{component}.{name.upper()}_PRM_SET", [value]
    )


def _trigger_param(fprime_test_api: IntegrationTestAPI, name: str, value: str):
    """Set a ModeManager parameter without clearing histories, resending on proven uplink loss.

    Delegates to common.send_command_preserving_history; requires
    apidManager.UnexpectedSequenceCount to be unfiltered (holds on formatted bench runs,
    not when /seq/startup.bin is active because sequences/startup.seq:1 filters it).
    """
    send_command_preserving_history(
        fprime_test_api, f"{component}.{name.upper()}_PRM_SET", [value]
    )


def _start_watchdog(fprime_test_api: IntegrationTestAPI):
    try:
        proves_send_and_assert_command(fprime_test_api, f"{_watchdog}.START_WATCHDOG")
    except Exception as e:
        logger.warning(f"Could not restart the watchdog: {e}")


@pytest.fixture
def restore_mode_parameters(fprime_test_api: IntegrationTestAPI):
    """Restore ModeManager parameters to FPP defaults and keep the watchdog running."""
    yield
    _start_watchdog(fprime_test_api)
    restore = [
        ("SafeModeRecoveryVoltage", "9.5"),
        ("SafeModeEntryVoltage", _PARAM_DEFAULTS["SafeModeEntryVoltage"]),
        ("SafeModeRecoveryVoltage", _PARAM_DEFAULTS["SafeModeRecoveryVoltage"]),
        ("SafeModeDebounceSeconds", _PARAM_DEFAULTS["SafeModeDebounceSeconds"]),
        ("COMM_LOSS_TIME", _PARAM_DEFAULTS["COMM_LOSS_TIME"]),
    ]
    for name, value in restore:
        try:
            _set_param(fprime_test_api, name, value)
        except Exception as e:  # keep restoring the rest
            logger.warning(f"Teardown: could not restore {name}: {e}")
    _start_watchdog(fprime_test_api)


def _enter_low_battery_from_live_voltage(fprime_test_api: IntegrationTestAPI):
    """Raise the thresholds above the board's voltage (a 2S pack tops out near 8.4 V)."""
    _set_param(fprime_test_api, "SafeModeRecoveryVoltage", "9.5")
    _set_param(fprime_test_api, "SafeModeDebounceSeconds", "2")
    _trigger_param(fprime_test_api, "SafeModeEntryVoltage", "9.0")
    entry = fprime_test_api.assert_event(f"{component}.AutoSafeModeEntry", timeout=15)
    assert str(entry.args[0].val) == SAFE_MODE_REASON_LOW_BATTERY
    voltage = entry.args[1].val
    assert 1.0 < voltage < 9.0, (
        f"AutoSafeModeEntry should carry the live INA219 voltage, got {voltage}"
    )
    # EnteringSafeMode follows AutoSafeModeEntry by about 1 ms and can arrive in a later
    # downlink read, so wait for it before a caller clears histories
    fprime_test_api.assert_event(f"{component}.EnteringSafeMode", timeout=5)


def _leave_low_battery_from_live_voltage(fprime_test_api: IntegrationTestAPI):
    """Drop both thresholds under the board's voltage: LOW_BATTERY safe mode ends on its own."""
    _set_param(fprime_test_api, "SafeModeEntryVoltage", "0.5")
    _trigger_param(fprime_test_api, "SafeModeRecoveryVoltage", "1.0")
    fprime_test_api.assert_event(f"{component}.AutoSafeModeExit", timeout=15)
    assert get_current_mode(fprime_test_api) == MODE_NORMAL


@pytest.mark.requires_battery
@pytest.mark.uart_only(
    reason="Uses a 5 s EnteringSafeMode timeout and 2 s debounce transition not yet radio-hardened like test_safe_14"
)
def test_safe_12_low_battery_follows_live_voltage(
    fprime_test_api: IntegrationTestAPI, start_gds, restore_mode_parameters
):
    """The real INA219 reading drives LOW_BATTERY safe mode in, and out again on its own."""
    _enter_low_battery_from_live_voltage(fprime_test_api)
    assert get_current_mode(fprime_test_api) == MODE_SAFE_MODE
    assert str(get_safe_mode_reason(fprime_test_api)) == SAFE_MODE_REASON_LOW_BATTERY
    _leave_low_battery_from_live_voltage(fprime_test_api)


@pytest.mark.requires_battery
@pytest.mark.uart_only(
    reason="Command loss stops the watchdog; a lossy radio link may not restart it within 44 s"
)
def test_safe_13_command_loss_keeps_low_battery_reason(
    fprime_test_api: IntegrationTestAPI, start_gds, restore_mode_parameters
):
    """Command loss in LOW_BATTERY safe mode preserves LOW_BATTERY reason and auto-recovery."""
    _enter_low_battery_from_live_voltage(fprime_test_api)

    fprime_test_api.clear_histories()
    _trigger_param(
        fprime_test_api, "COMM_LOSS_TIME", json.dumps({"seconds": 3, "useconds": 0})
    )
    try:
        fprime_test_api.assert_event(f"{component}.CommandLossDetected", timeout=15)
        time.sleep(1)
        fprime_test_api.assert_event_count(0, f"{component}.EnteringSafeMode")
    finally:
        _start_watchdog(fprime_test_api)
        _set_param(fprime_test_api, "COMM_LOSS_TIME", _PARAM_DEFAULTS["COMM_LOSS_TIME"])
        _start_watchdog(fprime_test_api)
    assert get_current_mode(fprime_test_api) == MODE_SAFE_MODE
    assert str(get_safe_mode_reason(fprime_test_api)) == SAFE_MODE_REASON_LOW_BATTERY

    _leave_low_battery_from_live_voltage(fprime_test_api)


@pytest.mark.requires_battery
def test_safe_14_invalid_mode_parameters_fall_back_to_defaults(
    fprime_test_api: IntegrationTestAPI, start_gds, restore_mode_parameters
):
    """Invalid mode parameters are reported and ignored; runnable over both UART and radio."""
    _trigger_param(fprime_test_api, "SafeModeEntryVoltage", "9.0")
    fprime_test_api.assert_event(f"{component}.ModeParametersInvalid", timeout=5)
    time.sleep(SAFE_MODE_DEBOUNCE_SECONDS + 3)
    fprime_test_api.assert_event_count(0, f"{component}.AutoSafeModeEntry")
    assert get_current_mode(fprime_test_api) == MODE_NORMAL

    # A valid set clears the report, so the next bad one is reported again
    _set_param(
        fprime_test_api, "SafeModeEntryVoltage", _PARAM_DEFAULTS["SafeModeEntryVoltage"]
    )
    time.sleep(2)
    # Sent 2 s after a reply, this command overlapped the board's next downlink frame (one per
    # 2.1 s on the half-duplex LoRa link) and was lost. Send right behind a fresh reply instead.
    assert get_current_mode(fprime_test_api) == MODE_NORMAL
    fprime_test_api.clear_histories()
    try:
        _trigger_param(
            fprime_test_api,
            "COMM_LOSS_TIME",
            json.dumps({"seconds": 0, "useconds": 500000}),
        )
        fprime_test_api.assert_event(f"{component}.ModeParametersInvalid", timeout=5)
        time.sleep(3)
        fprime_test_api.assert_event_count(0, f"{component}.CommandLossDetected")
    finally:
        _start_watchdog(fprime_test_api)
        _set_param(fprime_test_api, "COMM_LOSS_TIME", _PARAM_DEFAULTS["COMM_LOSS_TIME"])


def _get_load_switch_states(
    fprime_test_api: IntegrationTestAPI, switches: list[str]
) -> dict[str, str]:
    """Read each switch's GPIO state with GET_IS_ON."""
    states = {}
    for switch in switches:
        fprime_test_api.clear_histories()
        proves_send_and_assert_command(fprime_test_api, f"{switch}.GET_IS_ON")
        event: EventData = fprime_test_api.assert_event(f"{switch}.IsOn", timeout=5)
        states[switch] = event.args[0].val
    return states


def test_safe_15_exit_safe_mode_powers_faces_not_payloads(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """MM0005/MM0006: safe mode turns all switches off; EXIT_SAFE_MODE powers faces, not payloads."""
    proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")
    switches = FACE_LOAD_SWITCHES + PAYLOAD_LOAD_SWITCHES
    in_safe_mode = _get_load_switch_states(fprime_test_api, switches)
    assert in_safe_mode == dict.fromkeys(switches, "OFF"), (
        f"Safe mode should turn every load switch off, got {in_safe_mode}"
    )

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.EXIT_SAFE_MODE",
        events=[f"{component}.ExitingSafeMode"],
    )

    after_exit = _get_load_switch_states(fprime_test_api, switches)
    expected = dict.fromkeys(FACE_LOAD_SWITCHES, "ON") | dict.fromkeys(
        PAYLOAD_LOAD_SWITCHES, "OFF"
    )
    assert after_exit == expected, (
        f"EXIT_SAFE_MODE should power the faces and leave payloads off, got {after_exit}"
    )


# The native_sim sensor files sit next to the flight clock file (sim/README.md, "Script the sensors").
_flight_clock_file = os.environ.get("PROVES_FLIGHT_CLOCK_FILE")
SIM_RUN_DIR = os.path.dirname(_flight_clock_file) if _flight_clock_file else None


def _write_sim_sensor(name: str, line: str):
    """Replace a native_sim sensor file atomically, so the sim never reads half a line."""
    staging = os.path.join(SIM_RUN_DIR, f".{name}")
    with open(staging, "w", encoding="utf-8") as f:
        f.write(f"{line}\n")
    os.replace(staging, os.path.join(SIM_RUN_DIR, name))


@pytest.mark.skipif(
    SIM_RUN_DIR is None, reason="Needs native_sim to fail the INA219 reads"
)
def test_safe_16_unreadable_battery_enters_safe_mode(
    fprime_test_api: IntegrationTestAPI, start_gds, restore_mode_parameters
):
    """
    Failed battery reads put the board in BATTERY_UNKNOWN safe mode after the debounce. A ground
    EXIT_SAFE_MODE overrides the dead sensor so it stays NORMAL, and a good read ends the override.
    """
    debounce_s = 2
    _set_param(fprime_test_api, "SafeModeDebounceSeconds", str(debounce_s))
    sensor = "ina219_sys.txt"
    sensor_path = os.path.join(SIM_RUN_DIR, sensor)
    try:
        fprime_test_api.clear_histories()
        _write_sim_sensor(sensor, "fetch-error")
        entry = fprime_test_api.assert_event(
            f"{component}.AutoSafeModeEntry", timeout=15
        )
        assert str(entry.args[0].val) == SAFE_MODE_REASON_BATTERY_UNKNOWN
        assert get_current_mode(fprime_test_api) == MODE_SAFE_MODE

        proves_send_and_assert_command(fprime_test_api, f"{component}.EXIT_SAFE_MODE")
        # A retry clears histories before re-sending EXIT_SAFE_MODE, and a second send in NORMAL
        # is an OK no-op that does not re-emit the one-shot BatteryUnknownOverride event; fall back
        # to BatteryUnknownOverride telemetry if a retry dropped the event.
        override = fprime_test_api.await_event(
            f"{component}.BatteryUnknownOverride", start=0, timeout=5
        )
        if override is not None:
            assert override.args[0].val is True
        else:
            override_tlm = fprime_test_api.assert_telemetry(
                f"{component}.BatteryUnknownOverride", value=True, start=0, timeout=35
            )
            assert override_tlm.get_val() is True
        fprime_test_api.clear_histories()
        time.sleep(debounce_s + 2)
        fprime_test_api.assert_event_count(0, f"{component}.AutoSafeModeEntry")
        assert get_current_mode(fprime_test_api) == MODE_NORMAL

        fprime_test_api.clear_histories()
        os.remove(sensor_path)
        cleared = fprime_test_api.assert_event(
            f"{component}.BatteryUnknownOverride", timeout=5
        )
        assert cleared.args[0].val is False
    finally:
        if os.path.exists(sensor_path):
            os.remove(sensor_path)
            # Wait for a valid 1 Hz read tick so EXIT_SAFE_MODE below sees a healthy sensor
            # and cannot latch BatteryUnknownOverride(true).
            time.sleep(2)
        # Not ensure_normal_mode(): auto-recovery can win the race here, and its missing
        # ExitingSafeMode event would raise and mask the test's own failure.
        if get_current_mode(fprime_test_api) != MODE_NORMAL:
            proves_send_and_assert_command(
                fprime_test_api, f"{component}.EXIT_SAFE_MODE"
            )
            if get_current_mode(fprime_test_api) != MODE_NORMAL:
                logger.warning("Cleanup: still not in NORMAL after EXIT_SAFE_MODE")
