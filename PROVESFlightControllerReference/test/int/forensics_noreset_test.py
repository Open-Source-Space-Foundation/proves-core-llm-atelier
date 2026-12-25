"""
forensics_noreset_test.py:

SCRATCH, never merge. Run by .github/workflows/bench.yaml on the scratch branch around tools/ci/board-forensics.sh: the "before"
phase records the boot count and board time, the "after" phase checks the boot count is unchanged and the board clock
moved on by at least the reading's length. Skips unless FORENSICS_PHASE is set.
"""

import json
import os

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.uart_only]

startup_manager = "ReferenceDeployment.startupManager"
PHASE = os.environ.get("FORENSICS_PHASE")
STATE = os.environ.get("FORENSICS_STATE", "forensics-state.json")


def _boot_count_and_time(api: IntegrationTestAPI) -> tuple[int, float]:
    proves_send_and_assert_command(api, "CdhCore.cmdDisp.CMD_NO_OP")
    api.clear_histories()
    proves_send_and_assert_command(api, f"{startup_manager}.GET_BOOT_COUNT")
    event = api.assert_event(f"{startup_manager}.CurrentBootCount", start=0, timeout=5)
    return int(event.args[0].val), float(event.time.seconds) + event.time.useconds / 1e6


def test_board_keeps_running(fprime_test_api: IntegrationTestAPI, start_gds):
    """The forensics reading neither resets the board nor stops its clock"""
    if PHASE not in ("before", "after"):
        pytest.skip("Run by bench.yaml on the scratch branch with FORENSICS_PHASE set")
    count, board_s = _boot_count_and_time(fprime_test_api)
    print(f"{PHASE}: boot count {count}, board time {board_s:.3f} s")
    if PHASE == "before":
        with open(STATE, "w") as f:
            json.dump({"count": count, "board_s": board_s}, f)
        return
    with open(STATE) as f:
        before = json.load(f)
    assert count == before["count"], (
        f"boot count {before['count']} -> {count}: the board rebooted"
    )
    assert board_s - before["board_s"] >= 10, (
        f"board time {before['board_s']:.3f} -> {board_s:.3f} s"
    )
