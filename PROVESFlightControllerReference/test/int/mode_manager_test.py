"""
safe_mode_test.py:

Integration tests for the ModeManager component (Normal <-> Safe mode transitions).

Tests cover:
- CurrentSafeModeReason verification via command/event
- Safe mode reason tracking (GROUND_COMMAND, LOW_BATTERY, SYSTEM_FAULT, COMMAND_LOSS)
- Auto safe mode entry due to low voltage (manual test - requires voltage control)
- Auto safe mode exit/recovery when voltage > 8V (manual test - requires voltage control)
- Unintended reboot detection (manual test - requires reboot)
- Command loss detection via RTC time jump (automated, requires reboot)

SafeModeReason Test Coverage:
| Reason           | Value | Test                    | Status                          |
|------------------|-------|-------------------------|---------------------------------|
| NONE             | 0     | test_safe_01, 03        | ✅ Automated                    |
| LOW_BATTERY      | 1     | test_safe_12, 13        | ✅ Automated (05/06 manual)     |
| SYSTEM_FAULT     | 2     | test_safe_07            | ⏸️ Manual (power cycle)         |
| GROUND_COMMAND   | 3     | test_safe_02, 04, 10, 15| ✅ Automated (10: slow, reboot) |
| EXTERNAL_REQUEST | 4     | N/A                     | ❌ Internal port only           |
| LORA             | 5     | N/A                     | ❌ Internal port only           |
| COMMAND_LOSS     | 6     | test_safe_09            | ✅ Automated (slow, reboot)     |
| BATTERY_UNKNOWN  | 7     | test_safe_16            | ✅ Automated (native_sim only)  |

Note: EXTERNAL_REQUEST is triggered via forceSafeMode port (used by other components).
      LORA is triggered by LoRa driver when communication timeout/fault occurs.
      These cannot be tested via ground commands in integration tests.

Total: 16 tests (12 automated, 4 manual). test_safe_12 and 13 drive LOW_BATTERY from the live INA219
reading by moving the thresholds around it, so they need no voltage control.
test_safe_15 checks that EXIT_SAFE_MODE powers the faces and not the payloads.
test_safe_16 fails the INA219 reads on native_sim to drive BATTERY_UNKNOWN and the ground override.

SafeModeReason enum values: NONE=0, LOW_BATTERY=1, SYSTEM_FAULT=2, GROUND_COMMAND=3, EXTERNAL_REQUEST=4, LORA=5, COMMAND_LOSS=6, BATTERY_UNKNOWN=7
Mode enum values: SAFE_MODE=1, NORMAL=2
"""

import json
import logging
import os
import time
import warnings
from datetime import datetime, timezone
from pathlib import Path

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.data_types.event_data import EventData
from fprime_gds.common.models.serialize.time_type import TimeType
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

logger = logging.getLogger(__name__)

component = "ReferenceDeployment.modeManager"

# Voltage thresholds (must match ModeManager.hpp constants)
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
_reset_manager = "ReferenceDeployment.resetManager"
_cmd_seq = "ReferenceDeployment.cmdSeq"
_file_manager = "FileHandling.fileManager"
_detumble_manager = "ReferenceDeployment.detumbleManager"

STARTUP_SEQUENCE = Path(__file__).parents[3] / "sequences" / "startup.seq"
STARTUP_SEQUENCE_ON_BOARD = "/seq/startup.bin"
# Waits past T+45 min, where the old startup sequence sent EXIT_SAFE_MODE, and T+50 min,
# where it sets detumble to AUTO.
STARTUP_SEQUENCE_DETUMBLE_AUTO_WAIT_S = 51 * 60

# Mode enum values
MODE_SAFE_MODE = "SAFE_MODE"
MODE_NORMAL = "NORMAL"


def get_current_mode(fprime_test_api: IntegrationTestAPI) -> str:
    """Helper function to get current mode via command and event"""
    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.GET_CURRENT_MODE",
    )

    result: EventData = fprime_test_api.assert_event(
        f"{component}.CurrentModeReading", timeout=5
    )

    return result.args[0].val


def get_safe_mode_reason(fprime_test_api: IntegrationTestAPI) -> str:
    """Helper function to get safe mode reason via command and event"""
    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.GET_SAFE_MODE_REASON",
    )

    result: EventData = fprime_test_api.assert_event(
        f"{component}.CurrentSafeModeReasonReading", timeout=5
    )

    return result.args[0].val


@pytest.fixture(autouse=True)
def setup_and_teardown(fprime_test_api: IntegrationTestAPI, start_gds):
    """
    Setup before each test and cleanup after.
    Ensures clean NORMAL state with explicit verification.
    """
    # Check current mode before setup
    current_mode = get_current_mode(fprime_test_api)

    # If in SAFE_MODE, exit to NORMAL
    if current_mode == MODE_SAFE_MODE:
        logger.info("Setup: Component in SAFE_MODE, exiting to NORMAL...")

        # Get safe mode reason for diagnostics
        reason = get_safe_mode_reason(fprime_test_api)
        logger.info(f"Setup: Safe mode reason = {reason}")

        try:
            proves_send_and_assert_command(
                fprime_test_api,
                f"{component}.EXIT_SAFE_MODE",
                events=[f"{component}.ExitingSafeMode"],
            )
            logger.info("Setup: Successfully exited safe mode")
        except Exception as e:
            pytest.fail(
                f"Setup failed: Cannot exit safe mode (reason: {reason}). Error: {e}"
            )

    # Clear histories AFTER state initialization
    fprime_test_api.clear_histories()

    # Verify we're in NORMAL mode before test starts
    final_mode = get_current_mode(fprime_test_api)
    if final_mode != MODE_NORMAL:
        pytest.fail(f"Setup failed: Expected NORMAL mode, got {final_mode}")

    yield

    # Teardown: Return to NORMAL state for next test
    try:
        mode = get_current_mode(fprime_test_api)
        if mode == MODE_SAFE_MODE:
            proves_send_and_assert_command(
                fprime_test_api,
                f"{component}.EXIT_SAFE_MODE",
                events=[f"{component}.ExitingSafeMode"],
            )
            logger.info("Teardown: Exited safe mode")
    except Exception as e:
        logger.warning(f"Teardown: Could not return to NORMAL state: {e}")


# ==============================================================================
# SafeModeReason Tests
# ==============================================================================


def test_safe_01_initial_safe_mode_reason_is_none(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    Test that CurrentSafeModeReason is NONE when not in safe mode.
    """
    # Ensure we're in NORMAL mode
    mode = get_current_mode(fprime_test_api)

    if mode != MODE_NORMAL:
        # Not in NORMAL mode, skip test
        pytest.skip("Not in NORMAL mode - cannot verify initial reason")

    # Verify safe mode reason is NONE
    reason = get_safe_mode_reason(fprime_test_api)

    assert SAFE_MODE_REASON_NONE in str(reason).upper(), (
        f"Safe mode reason should be NONE, got {reason}"
    )


def test_safe_02_ground_command_sets_reason(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    Test that FORCE_SAFE_MODE command sets reason to GROUND_COMMAND.
    Verifies:
    - CurrentSafeModeReason = GROUND_COMMAND after command
    - EnteringSafeMode event contains "Ground command"

    Precondition: Must start in NORMAL mode
    """
    # Verify precondition (defense in depth)
    mode = get_current_mode(fprime_test_api)
    if mode != MODE_NORMAL:
        pytest.fail(
            f"Test precondition failed: Must start in NORMAL mode, "
            f"currently in mode {mode}"
        )

    # Enter safe mode via ground command
    fprime_test_api.clear_histories()
    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.FORCE_SAFE_MODE",
        events=[f"{component}.ManualSafeModeEntry"],
    )
    time.sleep(2)

    # Verify EnteringSafeMode event mentions ground command
    # (Must check BEFORE calling proves_send_and_assert_command again, as it clears histories)
    events = fprime_test_api.get_event_test_history()
    entering_events = [
        e for e in events if "EnteringSafeMode" in str(e.get_template().get_name())
    ]
    assert len(entering_events) > 0, "Should have EnteringSafeMode event"
    assert "Ground command" in entering_events[-1].get_display_text(), (
        "EnteringSafeMode reason should mention Ground command"
    )

    # Verify safe mode reason is GROUND_COMMAND
    reason = get_safe_mode_reason(fprime_test_api)

    assert SAFE_MODE_REASON_GROUND_COMMAND in str(reason).upper(), (
        f"Safe mode reason should be GROUND_COMMAND, got {reason}"
    )


def test_safe_03_exit_clears_reason(fprime_test_api: IntegrationTestAPI, start_gds):
    """
    Test that EXIT_SAFE_MODE clears the safe mode reason to NONE.
    """
    # Enter safe mode
    proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")
    time.sleep(2)

    # Verify in safe mode with reason set
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE"

    # Exit safe mode
    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.EXIT_SAFE_MODE",
        events=[f"{component}.ExitingSafeMode"],
    )
    time.sleep(2)

    # Verify reason is cleared to NONE
    reason = get_safe_mode_reason(fprime_test_api)

    assert SAFE_MODE_REASON_NONE in str(reason).upper(), (
        f"Safe mode reason should be NONE after exit, got {reason}"
    )


FACE_LOAD_SWITCHES = [
    f"ReferenceDeployment.face{n}LoadSwitch" for n in (0, 1, 2, 3, 4, 5)
]
PAYLOAD_LOAD_SWITCHES = [
    "ReferenceDeployment.payloadPowerLoadSwitch",
    "ReferenceDeployment.payloadBatteryLoadSwitch",
]


def get_load_switch_states(
    fprime_test_api: IntegrationTestAPI, switches: list[str]
) -> dict[str, str]:
    """Read each switch's GPIO state with GET_IS_ON"""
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
    """
    MM0005/MM0006: safe mode turns every load switch off, and EXIT_SAFE_MODE turns
    the six faces back on while both payload switches stay off.
    """
    proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")
    switches = FACE_LOAD_SWITCHES + PAYLOAD_LOAD_SWITCHES
    in_safe_mode = get_load_switch_states(fprime_test_api, switches)
    assert in_safe_mode == dict.fromkeys(switches, "OFF"), (
        f"Safe mode should turn every load switch off, got {in_safe_mode}"
    )

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.EXIT_SAFE_MODE",
        events=[f"{component}.ExitingSafeMode"],
    )

    after_exit = get_load_switch_states(fprime_test_api, switches)
    expected = dict.fromkeys(FACE_LOAD_SWITCHES, "ON") | dict.fromkeys(
        PAYLOAD_LOAD_SWITCHES, "OFF"
    )
    assert after_exit == expected, (
        f"EXIT_SAFE_MODE should power the faces and leave payloads off, got {after_exit}"
    )


def test_safe_04_no_auto_recovery_for_ground_command(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    Test that safe mode entered via GROUND_COMMAND does NOT auto-recover.
    Even if voltage is healthy, must use EXIT_SAFE_MODE command.
    Verifies:
    - Safe mode persists after debounce period + margin
    - No AutoSafeModeExit event is emitted
    """
    # Enter safe mode via ground command
    proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")
    time.sleep(2)

    # Verify in safe mode with GROUND_COMMAND reason
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE"

    fprime_test_api.clear_histories()

    # Wait for debounce period + margin (should NOT auto-recover)
    logger.info(
        f"Waiting {SAFE_MODE_DEBOUNCE_SECONDS + 3} seconds to verify no auto-recovery..."
    )
    time.sleep(SAFE_MODE_DEBOUNCE_SECONDS + 3)

    # Verify still in safe mode
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, (
        "Should still be in SAFE_MODE (no auto-recovery for GROUND_COMMAND reason)"
    )

    # Verify no AutoSafeModeExit event
    events = fprime_test_api.get_event_test_history()
    auto_exit_events = [
        e for e in events if "AutoSafeModeExit" in str(e.get_template().get_name())
    ]
    assert len(auto_exit_events) == 0, (
        "Should NOT have AutoSafeModeExit event for GROUND_COMMAND reason"
    )


# ==============================================================================
# Manual Tests - Require Voltage Control
# ==============================================================================


@pytest.mark.skip(reason="Requires voltage control - run manually with low battery")
def test_safe_05_auto_entry_low_voltage(fprime_test_api: IntegrationTestAPI, start_gds):
    """
    Test automatic entry into safe mode due to low voltage.

    MANUAL TEST - requires ability to control battery voltage:
    1. Ensure in NORMAL mode
    2. Lower battery voltage below SAFE_MODE_ENTRY_VOLTAGE (6.7V) for SAFE_MODE_DEBOUNCE_SECONDS
    3. Verify AutoSafeModeEntry event is emitted with reason=LOW_BATTERY
    4. Verify mode changes to SAFE_MODE
    5. Verify CurrentSafeModeReason = LOW_BATTERY

    Expected behavior:
    - Voltage must be below 6.7V threshold for 10 consecutive seconds (1Hz checks)
    - A failed voltage read is not a fault: it skips the check and breaks the run of low readings
    - AutoSafeModeEntry event emitted with reason=LOW_BATTERY and voltage value
    - Mode changes to SAFE_MODE
    - All 8 load switches turned OFF
    """
    # Ensure in NORMAL mode
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_NORMAL, "Should start in NORMAL mode"

    fprime_test_api.clear_histories()

    # --- MANUAL STEP: Lower voltage below 6.7V for 10+ seconds ---
    logger.info(
        f"MANUAL: Lower voltage below {SAFE_MODE_ENTRY_VOLTAGE}V for {SAFE_MODE_DEBOUNCE_SECONDS}+ seconds"
    )
    time.sleep(SAFE_MODE_DEBOUNCE_SECONDS + 5)

    # Verify AutoSafeModeEntry event
    fprime_test_api.assert_event(f"{component}.AutoSafeModeEntry", timeout=5)

    # Verify mode is SAFE_MODE
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE after low voltage"

    # Verify reason is LOW_BATTERY
    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_LOW_BATTERY in str(reason).upper(), (
        f"Safe mode reason should be LOW_BATTERY, got {reason}"
    )


@pytest.mark.skip(
    reason="Requires voltage control - run manually with battery recovery"
)
def test_safe_06_auto_recovery_voltage(fprime_test_api: IntegrationTestAPI, start_gds):
    """
    Test automatic recovery from safe mode when voltage recovers.

    MANUAL TEST - requires ability to control battery voltage:
    1. Enter safe mode with LOW_BATTERY reason (use test_safe_05 first or simulate)
    2. Raise battery voltage above SAFE_MODE_RECOVERY_VOLTAGE (8.0V) for SAFE_MODE_DEBOUNCE_SECONDS
    3. Verify AutoSafeModeExit event is emitted with recovered voltage
    4. Verify mode changes to NORMAL
    5. Verify CurrentSafeModeReason = NONE

    Expected behavior:
    - Only works if reason is LOW_BATTERY (not SYSTEM_FAULT or GROUND_COMMAND)
    - Voltage must be above 8.0V threshold for 10 consecutive seconds
    - AutoSafeModeExit event emitted with voltage value
    - Mode changes to NORMAL
    - Face switches (0-5) turned ON
    """
    # This test assumes we're in safe mode with LOW_BATTERY reason
    # In real testing, run test_safe_05 first or manually set up the state

    # Verify in safe mode with LOW_BATTERY reason
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE"

    reason = get_safe_mode_reason(fprime_test_api)
    # Skip if not LOW_BATTERY reason
    if SAFE_MODE_REASON_LOW_BATTERY not in str(reason).upper():
        pytest.skip("Safe mode reason is not LOW_BATTERY - auto-recovery won't work")

    fprime_test_api.clear_histories()

    # --- MANUAL STEP: Raise voltage above 8.0V for 10+ seconds ---
    logger.info(
        f"MANUAL: Raise voltage above {SAFE_MODE_RECOVERY_VOLTAGE}V for {SAFE_MODE_DEBOUNCE_SECONDS}+ seconds"
    )
    time.sleep(SAFE_MODE_DEBOUNCE_SECONDS + 5)

    # Verify AutoSafeModeExit event
    fprime_test_api.assert_event(f"{component}.AutoSafeModeExit", timeout=5)

    # Verify mode is NORMAL
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_NORMAL, "Should be in NORMAL mode after recovery"

    # Verify reason is cleared to NONE
    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_NONE in str(reason).upper(), (
        f"Safe mode reason should be NONE after recovery, got {reason}"
    )


@pytest.mark.skip(reason="Requires reboot - run manually with power cycle")
def test_safe_07_unintended_reboot_detection(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    Test unintended reboot detection and automatic safe mode entry.

    MANUAL TEST - requires power cycle without clean shutdown:
    1. Ensure in NORMAL mode
    2. Power cycle the board WITHOUT using COLD_RESET or WARM_RESET commands
    3. On boot, verify UnintendedRebootDetected event is emitted
    4. Verify mode is SAFE_MODE
    5. Verify CurrentSafeModeReason = SYSTEM_FAULT
    6. Verify auto-recovery does NOT work (must use EXIT_SAFE_MODE)

    Expected behavior:
    - cleanShutdown flag is 0 (not set by prepareForReboot)
    - On boot, ModeManager detects unintended reboot
    - Enters SAFE_MODE with reason = SYSTEM_FAULT
    - Requires manual EXIT_SAFE_MODE to recover (no auto-recovery)
    """
    # This test requires a power cycle, so we can only verify the aftermath

    # Check for UnintendedRebootDetected event (may have been emitted at boot)
    events = fprime_test_api.get_event_test_history()
    unintended_events = [
        e
        for e in events
        if "UnintendedRebootDetected" in str(e.get_template().get_name())
    ]

    if len(unintended_events) == 0:
        pytest.skip("No UnintendedRebootDetected event - board may have booted cleanly")

    # Verify in safe mode
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE after unintended reboot"

    # Verify reason is SYSTEM_FAULT
    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_SYSTEM_FAULT in str(reason).upper(), (
        f"Safe mode reason should be SYSTEM_FAULT, got {reason}"
    )


def _set_rtc_time(fprime_test_api: IntegrationTestAPI, dt: datetime):
    """Helper to set the RTC to a specific datetime"""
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
    """Helper to get current boot count via startupManager command"""
    fprime_test_api.clear_histories()
    proves_send_and_assert_command(
        fprime_test_api, f"{_startup_manager}.GET_BOOT_COUNT"
    )
    result: EventData = fprime_test_api.assert_event(
        f"{_startup_manager}.CurrentBootCount", timeout=3
    )
    return result.args[0].val


@pytest.mark.skip(reason="Requires reboot - run manually to verify clean shutdown")
def test_safe_08_clean_reboot_no_safe_mode(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    Test that intentional reboot (via COLD_RESET/WARM_RESET) does NOT trigger safe mode.

    MANUAL TEST - requires reboot via command:
    1. Ensure in NORMAL mode
    2. Issue COLD_RESET or WARM_RESET command
    3. After reboot, verify NO UnintendedRebootDetected event
    4. Verify mode restored to previous state (NORMAL)
    5. Verify CurrentSafeModeReason = NONE

    Expected behavior:
    - prepareForReboot is called before sys_reboot()
    - cleanShutdown flag is set to 1
    - On boot, ModeManager sees clean shutdown, no safe mode entry
    - Mode restored from persistent state
    """
    # Ensure in NORMAL mode before reboot
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_NORMAL, "Should be in NORMAL mode before reboot"

    # Issue reboot command (this will disconnect GDS)
    logger.info("Issuing WARM_RESET command - GDS will disconnect")
    fprime_test_api.send_command("ReferenceDeployment.resetManager.WARM_RESET", [])

    # --- MANUAL STEP: Reconnect GDS after reboot ---
    logger.info("MANUAL: Reconnect GDS after board reboots")
    time.sleep(30)  # Wait for reboot

    # After reconnect, verify no unintended reboot detection
    fprime_test_api.clear_histories()
    time.sleep(5)  # Allow time for events to be received

    events = fprime_test_api.get_event_test_history()
    unintended_events = [
        e
        for e in events
        if "UnintendedRebootDetected" in str(e.get_template().get_name())
    ]
    assert len(unintended_events) == 0, (
        "Should NOT have UnintendedRebootDetected event after clean reboot"
    )

    # Verify in NORMAL mode
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_NORMAL, "Should be in NORMAL mode after clean reboot"

    # Verify reason is NONE
    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_NONE in str(reason).upper(), (
        f"Safe mode reason should be NONE after clean reboot, got {reason}"
    )


# ==============================================================================
# Automated Tests - Require Reboot
# ==============================================================================


@pytest.mark.slow
@pytest.mark.uart_only(reason="Requires reboot and GDS reconnect")
@pytest.mark.requires_watchdog_jumper
def test_safe_09_command_loss_triggers_safe_mode_and_reboot(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    Test that command loss (no authenticated packet within COMM_LOSS_TIME) triggers safe mode
    with reason COMMAND_LOSS and a hardware power cycle via the watchdog.

    Uses an RTC time jump to simulate the timeout without waiting the full 3-day period.
    The TIME_SET packet stamps m_lastPacketRoutedTime with T0 (via packetRouted_handler,
    called before the RTC actually changes), then the next 1Hz tick sees currentTime = T0 + 4 days
    > T0 + COMM_LOSS_TIME (3 days) and triggers command loss.

    Verifies:
    - CommandLossDetected event is emitted
    - EnteringSafeMode event mentions loss of contact
    - Watchdog is stopped, causing a hardware power cycle
    - Boot count increments by 1
    - After reboot, mode is SAFE_MODE with reason COMMAND_LOSS (persisted across reboot)

    Precondition: Must start in NORMAL mode (enforced by setup_and_teardown fixture).
    Teardown: fixture exits safe mode after verification.
    """
    # Ensure watchdog is running so stopWatchdog causes a hardware reset
    proves_send_and_assert_command(fprime_test_api, f"{_watchdog}.START_WATCHDOG")

    initial_boot_count = _get_boot_count(fprime_test_api)

    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{component}.COMM_LOSS_TIME_PRM_SET",
        ['{"seconds": 1, "useconds": 0}'],
    )

    # Wait for the 1Hz run_handler to detect command loss (at most 2 seconds)
    fprime_test_api.assert_event(f"{component}.CommandLossDetected", timeout=5)

    # EnteringSafeMode is emitted after CommandLossDetected (runSafeModeSequence
    # runs in between), so wait for it rather than reading the history now.
    entering_event = fprime_test_api.assert_event(
        f"{component}.EnteringSafeMode", timeout=10
    )
    assert "contact" in entering_event.get_display_text().lower(), (
        "EnteringSafeMode should mention loss of contact"
    )

    # stopWatchdog was called after safe mode entry — hardware reset expected in ~30 seconds
    logger.info("Waiting for hardware reboot triggered by watchdog stop (~60s)...")
    time.sleep(60.0)

    # Verify reboot occurred
    final_boot_count = _get_boot_count(fprime_test_api)
    assert final_boot_count == initial_boot_count + 1, (
        f"Boot count should increment by 1 after command loss reboot. "
        f"Before: {initial_boot_count}, After: {final_boot_count}"
    )

    # Verify safe mode state is persisted across the reboot
    mode = get_current_mode(fprime_test_api)
    assert mode == MODE_SAFE_MODE, "Should be in SAFE_MODE after command loss reboot"

    reason = get_safe_mode_reason(fprime_test_api)
    assert SAFE_MODE_REASON_COMMAND_LOSS in str(reason).upper(), (
        f"Safe mode reason should be COMMAND_LOSS after command loss reboot, got {reason}"
    )

    # Reset RTC to actual current time so subsequent tests are not affected
    _set_rtc_time(fprime_test_api, datetime.now(timezone.utc))


@pytest.mark.slow
@pytest.mark.uart_only(reason="Requires reboot and GDS reconnect")
def test_safe_10_ground_safe_mode_survives_reboot_and_startup_sequence(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """
    A ground-commanded safe mode stays latched through a reboot and the whole flight
    startup sequence that the reboot runs. Only a ground EXIT_SAFE_MODE may clear it.

    Run it on the sim, where the sleep waits on the flight clock:
        PYTEST_ARGS="-m slow -k test_safe_10 --file-uplink-chunk-size 204 --file-uplink-cooldown 0.4" \\
            sim/proof.sh mode_manager_test
    """
    fprime_test_api.send_command(f"{_file_manager}.CreateDirectory", ["/seq"])
    assert fprime_test_api.uplink_sequence_and_await_completion(
        str(STARTUP_SEQUENCE), STARTUP_SEQUENCE_ON_BOARD, timeout=60
    )
    try:
        proves_send_and_assert_command(fprime_test_api, f"{component}.FORCE_SAFE_MODE")

        start = TimeType().set_datetime(
            datetime.now(), time_base=TimeType.TimeBase("TB_DONT_CARE")
        )
        fprime_test_api.send_command(f"{_reset_manager}.WARM_RESET")
        fprime_test_api.assert_event(
            "CdhCore.version.FrameworkVersion", start=start, timeout=15
        )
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
    """
    A stored sequence that sends EXIT_SAFE_MODE while the board is in NORMAL runs on to
    its end. Boards in orbit still carry a startup.bin with that command.
    """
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
# They move thresholds around the board's own INA219 reading, so they need the battery
# board (skipped on a bare board, as power_monitor_test is). Parameters are PRM_SET only,
# never saved, so a reboot also restores them if a cancelled job skips the teardown.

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
    # F Prime upper-cases parameter names in the generated PRM_SET mnemonics
    proves_send_and_assert_command(
        fprime_test_api, f"{component}.{name.upper()}_PRM_SET", [value]
    )


_TRIGGER_SENDS = 3
_DISPATCHED = "CdhCore.cmdDisp.OpCodeDispatched"
_UPLINK_GAP = "apidManager.UnexpectedSequenceCount"
_SEQUENCE_COUNT_MODULUS = 16384  # 14-bit CCSDS space packet sequence count


def _events_since(fprime_test_api: IntegrationTestAPI, start: int, name_suffix: str):
    history = fprime_test_api.get_event_test_history().retrieve(start)
    return [
        e for e in history if e.get_template().get_full_name().endswith(name_suffix)
    ]


def _report_resend(message: str):
    logger.warning(message)
    warnings.warn(message, stacklevel=3)


def _trigger_param(fprime_test_api: IntegrationTestAPI, name: str, value: str):
    """Set a parameter, keeping the histories, so the event it causes stays visible.

    A send that gets no OpCodeDispatched back is resent, up to 3 sends in all. A resend counts
    only when the board's ApidManager reports the uplink sequence gap the lost frame left, so a
    board that heard the command and went quiet still fails.
    """
    command = f"{component}.{name.upper()}_PRM_SET"
    opcode = fprime_test_api.translate_command_name(command)
    for send in range(1, _TRIGGER_SENDS + 1):
        sent_at = fprime_test_api.get_event_test_history().size()
        try:
            fprime_test_api.send_and_assert_command(command, [value], timeout=10)
        except AssertionError:
            dispatched = [
                e
                for e in _events_since(fprime_test_api, sent_at, _DISPATCHED)
                if e.args[0].val == opcode
            ]
            if dispatched or send == _TRIGGER_SENDS:
                raise
            _report_resend(
                f"{command} {value}: no OpCodeDispatched for send {send}, resending"
            )
            continue
        if send > 1:
            # The gap must be exactly the frames this helper lost. A reboot restarts the
            # board's count and a frame the board heard leaves none, so neither passes.
            gaps = [
                e
                for e in _events_since(fprime_test_api, sent_at, _UPLINK_GAP)
                if (e.args[0].val - e.args[1].val) % _SEQUENCE_COUNT_MODULUS == send - 1
            ]
            assert gaps, (
                f"{command}: send {send} was answered but the board reported no uplink gap of"
                f" {send - 1} frame(s), so the earlier sends were not all lost on the link"
            )
            _report_resend(
                f"{command}: uplink frame loss confirmed by {gaps[0].get_str()}"
            )
        return


def _start_watchdog(fprime_test_api: IntegrationTestAPI):
    try:
        proves_send_and_assert_command(fprime_test_api, f"{_watchdog}.START_WATCHDOG")
    except Exception as e:
        logger.warning(f"Could not restart the watchdog: {e}")


@pytest.fixture
def restore_mode_parameters(fprime_test_api: IntegrationTestAPI):
    """Put the ModeManager parameters back to the FPP defaults and keep the watchdog running, pass or fail.

    The watchdog goes first: a command loss stops it, and the external watchdog cuts power about 44 s later.
    Recovery 9.5 V, then entry, then recovery keeps the entry/recovery pair valid from any state the tests leave.
    """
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
    # Recovery first, so entry never sits at or above it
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
    """
    A command loss in LOW_BATTERY safe mode does not re-enter safe mode or replace the reason,
    so voltage recovery still ends it. The watchdog it stops is restarted at once.
    """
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
    """
    Parameters that would flap the mode or power-cycle on every boot are reported and ignored.

    An entry voltage of 9 V above the 8 V recovery would put a board reading under 9 V in
    LOW_BATTERY safe mode within the 10 s debounce; a 0 s COMM_LOSS_TIME would stop the
    watchdog on the next tick.
    """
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
        if get_current_mode(fprime_test_api) == MODE_SAFE_MODE:
            proves_send_and_assert_command(
                fprime_test_api, f"{component}.EXIT_SAFE_MODE"
            )
