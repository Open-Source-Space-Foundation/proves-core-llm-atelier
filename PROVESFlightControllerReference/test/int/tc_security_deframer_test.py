"""
tc_security_deframer_test.py:

Integration tests for the anti-replay counter of the TcSecurityDeframer: it survives a reboot,
a torn record resumes ahead instead of at 0, and an out-of-range SEQ_NUM_WINDOW cannot lock out uplink.
"""

import struct
import tempfile
from datetime import datetime
from pathlib import Path

import pytest
from common import (
    cmdDispatch,
    proves_send_and_assert_command,
    write_next_sequence_number,
)
from fprime_gds.common.models.serialize.time_type import TimeType
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

# Corrupting a file and cold-resetting must not run over the radio, where a lost
# frame would leave the board rebooted mid-test.
pytestmark = [pytest.mark.uart_only]

uartDeframer = "ComCcsdsUart.tcSecurityDeframer"
loraDeframer = "ComCcsdsLora.tcSecurityDeframer"
resetManager = "ReferenceDeployment.resetManager"
DEFAULT_WINDOW = 50000
# SequenceStore::kMinRestoreMargin: a restore from a backup jumps at least this far
RESTORE_MARGIN = 1 << 20


def slot_record(value: int) -> bytes:
    """A slot file as the deframer writes it: the counter and its complement, big-endian."""
    return struct.pack(">II", value, ~value & 0xFFFFFFFF)


def uplink_bytes(fprime_test_api: IntegrationTestAPI, data: bytes, destination: str):
    with tempfile.TemporaryDirectory() as tempdir:
        source = Path(tempdir) / "slot.bin"
        source.write_bytes(data)
        fprime_test_api.clear_histories()
        fprime_test_api.uplink_file(source, destination)
        fprime_test_api.assert_event("FileReceived", timeout=30)


def get_seq_num(fprime_test_api: IntegrationTestAPI, deframer: str) -> int:
    proves_send_and_assert_command(fprime_test_api, f"{deframer}.GET_SEQ_NUM")
    return int(
        fprime_test_api.assert_event(
            f"{deframer}.SequenceNumberGet", start=0, timeout=5
        )
        .args[0]
        .val
    )


def warm_reset(fprime_test_api: IntegrationTestAPI) -> TimeType:
    start = TimeType().set_datetime(
        datetime.now(), time_base=TimeType.TimeBase("TB_DONT_CARE")
    )
    fprime_test_api.send_command(f"{resetManager}.WARM_RESET")
    fprime_test_api.assert_event(
        "CdhCore.version.FrameworkVersion", start=start, timeout=15
    )
    return start


def test_01_torn_record_resumes_one_margin_ahead(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """A slot that fails its check restores the other slot plus the margin, and the
    instance whose files are intact keeps its counter."""
    # The ground link here is UART, so nothing rewrites the LoRa instance's slots
    # before the reset: what is uplinked stays on disk.
    lora_before = get_seq_num(fprime_test_api, loraDeframer)
    try:
        uplink_bytes(
            fprime_test_api, slot_record(lora_before), "//sequence_number_lora.0"
        )
        uplink_bytes(fprime_test_api, b"\x00\x01\x02", "//sequence_number_lora.1")

        start = warm_reset(fprime_test_api)

        restored = fprime_test_api.assert_event(
            f"{loraDeframer}.SequenceNumberRestoredAhead", start=start, timeout=15
        )
        assert int(restored.args[0].val) == (lora_before + RESTORE_MARGIN) % 2**32
        # The UART instance restored its own record, so ground needs no resync.
        proves_send_and_assert_command(fprime_test_api, f"{cmdDispatch}.CMD_NO_OP")
    finally:
        proves_send_and_assert_command(
            fprime_test_api, f"{loraDeframer}.SET_SEQ_NUM", [str(lora_before)]
        )


def test_02_window_change_takes_effect_at_once(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """A valid PRM_SET of SEQ_NUM_WINDOW applies without a reboot."""
    board = get_seq_num(fprime_test_api, uartDeframer)
    try:
        proves_send_and_assert_command(
            fprime_test_api, f"{uartDeframer}.SEQ_NUM_WINDOW_PRM_SET", ["2"]
        )
        board = get_seq_num(fprime_test_api, uartDeframer)
        # Skip three numbers: distance 3 is outside a window of 2.
        write_next_sequence_number(board + 2)
        fprime_test_api.clear_histories()
        fprime_test_api.send_command(f"{cmdDispatch}.CMD_NO_OP")
        fprime_test_api.assert_event(
            f"{uartDeframer}.SequenceNumberInvalid", start=0, timeout=5
        )
    finally:
        write_next_sequence_number(board)
        proves_send_and_assert_command(
            fprime_test_api,
            f"{uartDeframer}.SEQ_NUM_WINDOW_PRM_SET",
            [str(DEFAULT_WINDOW)],
        )


@pytest.mark.parametrize("bad_window", [0, 0x80000000])
def test_03_out_of_range_window_is_ignored(
    fprime_test_api: IntegrationTestAPI, start_gds, bad_window: int
):
    """PRM_SET of an out-of-range SEQ_NUM_WINDOW falls back to the default at once,
    so authenticated commanding keeps working."""
    try:
        proves_send_and_assert_command(
            fprime_test_api,
            f"{uartDeframer}.SEQ_NUM_WINDOW_PRM_SET",
            [str(bad_window)],
        )
        event = fprime_test_api.assert_event(
            f"{uartDeframer}.SequenceNumberWindowInvalid", start=0, timeout=5
        )
        assert int(event.args[0].val) == bad_window
        assert int(event.args[1].val) == DEFAULT_WINDOW
        proves_send_and_assert_command(fprime_test_api, f"{cmdDispatch}.CMD_NO_OP")
    finally:
        proves_send_and_assert_command(
            fprime_test_api,
            f"{uartDeframer}.SEQ_NUM_WINDOW_PRM_SET",
            [str(DEFAULT_WINDOW)],
        )
