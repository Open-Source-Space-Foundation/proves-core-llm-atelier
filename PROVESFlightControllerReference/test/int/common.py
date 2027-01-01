"""
common.py:

This module provides a functions and constants shared by
integration tests for PROVES microcontroller hardware.
"""

import logging
import os
import random
import shutil
import tempfile
import time
import warnings
from collections.abc import Callable, Iterable
from functools import reduce

from fprime_gds.common.data_types.event_data import EventData
from fprime_gds.common.files.helpers import FileStates
from fprime_gds.common.testing_fw.api import IntegrationTestAPI
from fprime_gds.common.testing_fw.predicates import event_predicate

logger = logging.getLogger(__name__)

# Fibonacci backoff base values (seconds) indexed by attempt number (0-based).
# Used by proves_send_and_assert_command and conftest radio bring-up to spread
# retries across time and reduce half-duplex collisions on the LoRa radio link.
FIB_BACKOFF = [1, 1, 2, 3, 5, 8, 13]

cmdDispatch = "CdhCore.cmdDisp"
UPDATER = "Update.updater"
WORKER = "Update.worker"
FILE_MANAGER = "FileHandling.fileManager"
MODE_MANAGER = "ReferenceDeployment.modeManager"
RESET_MANAGER = "ReferenceDeployment.resetManager"
VERSION = "CdhCore.version"

MODE_SAFE_MODE = "SAFE_MODE"
MODE_NORMAL = "NORMAL"

_DISPATCHED_EVENT = "CdhCore.cmdDisp.OpCodeDispatched"
_UPLINK_GAP_EVENT = "apidManager.UnexpectedSequenceCount"
_SEQUENCE_COUNT_MODULUS = 16384  # 14-bit CCSDS space packet sequence count

UPDATE_TIMEOUT_S = 180
PREPARE_TIMEOUT_S = 60
# Larger chunks overflow the 248B TC frame and every DATA packet is silently dropped.
MAX_UPLINK_CHUNK = 204

# Raised to 5 by conftest when --with-radio is set; radio link is slower and
# lossier than UART so the wider retry budget absorbs transient packet drops.
_DEFAULT_RETRIES = 3

# After this many consecutive command failures the radio link is assumed to be
# in a bad state (e.g. TRANSMIT toggled off mid-sequence) and the registered
# recovery callback is invoked to re-enable TRANSMIT before the next retry.
RADIO_RECOVER_THRESHOLD = 3

# Callable registered by conftest when --with-radio is active.  Invoked inside
# proves_send_and_assert_command every RADIO_RECOVER_THRESHOLD failures to
# re-send TRANSMIT ENABLED and restore the RF downlink.
_radio_recover_fn: Callable[[], None] | None = None


def set_default_retries(n: int) -> None:
    global _DEFAULT_RETRIES
    _DEFAULT_RETRIES = n


def set_radio_recover_fn(fn: Callable[[], None] | None) -> None:
    """Register a callable to re-establish the radio link.

    When ``--with-radio`` is active, ``conftest`` registers a function that
    re-sends TRANSMIT ENABLED.  ``proves_send_and_assert_command`` calls it
    after every ``RADIO_RECOVER_THRESHOLD`` consecutive failures so that a
    stale or temporarily-disabled radio link does not permanently block command
    delivery over the rest of the test run.
    """
    global _radio_recover_fn
    _radio_recover_fn = fn


# The framer plugin's file holds the next sequence number it sends, and the plugin
# reads it on every frame (Framing/src/authenticate_plugin.py). The plugin honors
# PROVES_SEQUENCE_NUMBER_FILE, so the tests do too.
SEQUENCE_NUMBER_FILE = (
    os.environ.get("PROVES_SEQUENCE_NUMBER_FILE") or "./Framing/src/sequence_number.bin"
)


def write_next_sequence_number(board_seq: int) -> None:
    """Make ground's next frame carry the number after the board's last accepted one.

    Wrapped to the U32 sequence field. Written to a sibling file and renamed
    over the original, so the framer never reads a truncated file.
    """
    temporary = f"{SEQUENCE_NUMBER_FILE}.tmp"
    with open(temporary, "w", encoding="utf-8") as f:
        f.write(str((board_seq + 1) % 2**32))
    os.replace(temporary, SEQUENCE_NUMBER_FILE)


def sequence_number_at_or_after(a: int, b: int) -> bool:
    """Return whether U32 sequence number `a` equals `b` or is ahead of it.

    Serial number arithmetic (RFC 1982), as the deframer's validator uses, so
    the order holds across the 2**32 wrap: 1 is ahead of 0xFFFFFFFF.
    """
    return (a - b) % 2**32 < 2**31


def latest_sequence_number(numbers: Iterable[int]) -> int:
    """Return the number in `numbers` that is furthest ahead, wrap-aware."""
    return reduce(
        lambda latest, n: n if sequence_number_at_or_after(n, latest) else latest,
        numbers,
    )


def resync_sequence_number(
    fprime_test_api: IntegrationTestAPI,
    deframer: str = "ComCcsdsUart.tcSecurityDeframer",
) -> None:
    """Fast-forward the framer plugin's sequence file if the board's counter is ahead.

    After a reboot the board can expect a higher sequence number than ground
    holds and rejects every authenticated command until ground catches up.
    """
    fprime_test_api.clear_histories()
    fprime_test_api.send_command(f"{deframer}.GET_SEQ_NUM")
    evt = fprime_test_api.await_event(f"{deframer}.SequenceNumberGet", timeout=5)
    if evt is None:
        raise AssertionError(f"no {deframer}.SequenceNumberGet event within 5 seconds")
    board_seq = int(evt.args[0].val)
    try:
        with open(SEQUENCE_NUMBER_FILE, "r", encoding="utf-8") as f:
            ground_next = int(f.read().strip() or 0)
    except (OSError, ValueError):
        # No usable ground number to keep: take the board's.
        write_next_sequence_number(board_seq)
        return
    # Ground's next number is a replay unless it is past the board's last accepted.
    if sequence_number_at_or_after(board_seq, ground_next):
        write_next_sequence_number(board_seq)


def proves_send_and_assert_command(
    fprime_test_api: IntegrationTestAPI,
    command: str,
    args: list[str] = [],
    events: list[event_predicate] = [],
    retries: int | None = None,
):
    """Send command and assert completion

    PROVES microcontroller hardware responds more slowly than typical FPrime
    hardware which use microprocessors. As a result, some commands may
    take longer to complete. This function clears histories before sending
    the command, sets a longer timeout for command completion, and retries
    up to `retries` times if command assertion fails (default: module-level
    _DEFAULT_RETRIES, bumped to 5 for radio runs via --with-radio).
    """
    attempts = retries if retries is not None else _DEFAULT_RETRIES
    for attempt in range(attempts):
        fprime_test_api.clear_histories()
        try:
            fprime_test_api.send_and_assert_command(
                command,
                args,
                timeout=10,
                max_delay=10,
                events=[],
            )
            if events:
                fprime_test_api.assert_event_sequence(events, timeout=5)
            break
        except AssertionError:
            if attempt == attempts - 1:
                raise
            # After RADIO_RECOVER_THRESHOLD consecutive failures, re-enable
            # TRANSMIT before continuing to retry.  Rapid test-to-test state
            # transitions can leave the radio link in a dormant state — rapid
            # successive enable/disable cycles are not always reflected before
            # the next test's first command attempt.  Calling the recovery
            # function (registered by conftest when --with-radio is active)
            # re-sends TRANSMIT ENABLED so the link is live for the next try.
            if (
                _radio_recover_fn is not None
                and (attempt + 1) % RADIO_RECOVER_THRESHOLD == 0
            ):
                _radio_recover_fn()
            # Fibonacci backoff with ±50% jitter before the next retry.
            # The LoRa radio link is half-duplex: the satellite cannot receive
            # an uplink command while it is transmitting events/telemetry
            # downlink.  Retrying immediately can repeatedly collide with the
            # same downlink burst.  Spreading retries across Fibonacci-scaled
            # intervals with random jitter reduces collision probability.
            fib_backoff_sleep(attempt)


def fib_backoff_sleep(attempt: int) -> None:
    """Sleep for a Fibonacci-scaled interval with +/-50% jitter to avoid LoRa collisions."""
    base = FIB_BACKOFF[min(attempt, len(FIB_BACKOFF) - 1)]
    time.sleep(base * random.uniform(0.5, 1.5))


def _events_since(api: IntegrationTestAPI, start: int, name_suffix: str):
    history = api.get_event_test_history().retrieve(start)
    return [
        e for e in history if e.get_template().get_full_name().endswith(name_suffix)
    ]


def _report_resend(message: str) -> None:
    logger.warning(message)
    warnings.warn(message, stacklevel=3)


def send_command_preserving_history(
    api: IntegrationTestAPI,
    command: str,
    args: list[str] | None = None,
    *,
    max_sends: int = 3,
    timeout: float = 10,
) -> None:
    """Send a command without clearing histories, resending only on proven uplink loss.

    A send that gets no OpCodeDispatched back is resent up to ``max_sends`` times.
    A resend is accepted only when the board's ApidManager reports an uplink
    sequence-count gap equal to the number of lost sends, so a reboot or a board
    that heard the command and went silent still fails.

    Note on event filtering: ``sequences/startup.seq:1`` (and
    ``sequences/throttle_amateurs.seq:2``) explicitly filter
    ``ComCcsdsLora.apidManager.UnexpectedSequenceCount`` (ID 570462208). Bench
    integration runs format the filesystem first so ``/seq/startup.bin`` is absent
    and the event is unfiltered; on a board with ``startup.bin`` active, any LoRa
    resend fails loudly because the gap event is filtered rather than silently passing.
    """
    cmd_args = [] if args is None else args
    opcode = api.translate_command_name(command)
    for send in range(1, max_sends + 1):
        sent_at = api.get_event_test_history().size()
        try:
            api.send_and_assert_command(command, cmd_args, timeout=timeout)
        except AssertionError:
            dispatched = [
                e
                for e in _events_since(api, sent_at, _DISPATCHED_EVENT)
                if e.args[0].val == opcode
            ]
            if dispatched or send == max_sends:
                raise
            _report_resend(
                f"{command} {cmd_args}: no OpCodeDispatched for send {send}, resending"
            )
            continue
        if send > 1:
            # The gap must be exactly the frames this helper lost. A reboot restarts the
            # board's count and a frame the board heard leaves none, so neither passes.
            gaps = [
                e
                for e in _events_since(api, sent_at, _UPLINK_GAP_EVENT)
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


def get_current_mode(api: IntegrationTestAPI) -> str:
    """Query ModeManager.GET_CURRENT_MODE and return the reported mode string."""
    api.clear_histories()
    proves_send_and_assert_command(api, f"{MODE_MANAGER}.GET_CURRENT_MODE")
    result: EventData = api.assert_event(
        f"{MODE_MANAGER}.CurrentModeReading", timeout=5
    )
    return str(result.args[0].val)


def get_safe_mode_reason(api: IntegrationTestAPI) -> str:
    """Query ModeManager.GET_SAFE_MODE_REASON and return the reported reason string."""
    api.clear_histories()
    proves_send_and_assert_command(api, f"{MODE_MANAGER}.GET_SAFE_MODE_REASON")
    result: EventData = api.assert_event(
        f"{MODE_MANAGER}.CurrentSafeModeReasonReading", timeout=5
    )
    return str(result.args[0].val)


def ensure_normal_mode(api: IntegrationTestAPI) -> None:
    """Exit SAFE_MODE to NORMAL if ModeManager is currently in SAFE_MODE."""
    if get_current_mode(api) == MODE_SAFE_MODE:
        proves_send_and_assert_command(
            api,
            f"{MODE_MANAGER}.EXIT_SAFE_MODE",
            events=[f"{MODE_MANAGER}.ExitingSafeMode"],
        )


def reset_and_await_boot(
    api: IntegrationTestAPI,
    kind: str = "WARM_RESET",
    timeout: float = 20,
) -> int:
    """Clear histories, command ResetManager.<kind>, wait for FrameworkVersion, return start=0."""
    api.clear_histories()
    api.send_command(f"{RESET_MANAGER}.{kind}")
    api.assert_event(f"{VERSION}.FrameworkVersion", start=0, timeout=timeout)
    return 0


def assert_uplink_chunk(api: IntegrationTestAPI) -> None:
    """Fail fast on an uplink chunk size the board would silently drop."""
    chunk = api.pipeline.files.uplinker.chunk
    assert chunk <= MAX_UPLINK_CHUNK, (
        f"file-uplink chunk size {chunk} > {MAX_UPLINK_CHUNK}: "
        f"pass --file-uplink-chunk-size {MAX_UPLINK_CHUNK} to pytest"
    )


def onboard_crc(api: IntegrationTestAPI, dest: str, timeout: float = 120) -> int | None:
    """Return the board-computed CRC32 of ``dest``, or None on failure."""
    api.send_command(f"{FILE_MANAGER}.CalculateCrc", [dest])
    evt = api.await_event(f"{FILE_MANAGER}.CalculateCrcSucceeded", timeout=timeout)
    if evt is None:
        return None
    return evt.args[1].val


def uplink_uart(api: IntegrationTestAPI, local: str, dest: str, timeout: float) -> bool:
    """Uplink a temp copy of ``local`` (the GDS uplinker deletes its source) and wait for IDLE."""
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tmp:
        staged = tmp.name
    shutil.copyfile(local, staged)
    uplinker = api.pipeline.files.uplinker
    uplinker.enqueue(staged, dest)
    deadline = time.time() + timeout
    time.sleep(1)
    while time.time() < deadline and uplinker.state != FileStates.IDLE:
        time.sleep(1)
    return uplinker.state == FileStates.IDLE


def apply_uart_only_repeater(api: IntegrationTestAPI) -> None:
    """Downlink over UART only. The parameter is RAM-only, so re-apply after every reboot."""
    # [uart, lora, sband]; array arguments are passed as a JSON string.
    api.send_command(
        "ReferenceDeployment.downlinkRepeater.CHANNEL_ENABLED_PRM_SET",
        ['["ENABLED", "DISABLED", "DISABLED"]'],
    )
    time.sleep(1)


def restore_default_repeater(api: IntegrationTestAPI) -> None:
    """Restore downlinkRepeater.CHANNEL_ENABLED to its FPP default (LoRa only)."""
    # [uart, lora, sband]; matches BufferRepeaterDefaults.fpp.
    api.send_command(
        "ReferenceDeployment.downlinkRepeater.CHANNEL_ENABLED_PRM_SET",
        ['["DISABLED", "ENABLED", "DISABLED"]'],
    )
    time.sleep(1)
