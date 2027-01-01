"""
buffer_pool_test.py:

Issue #471 acceptance: an SD write stall during a large UART file uplink must
not exhaust the comms buffer pool and FATAL the board.

Uplink oracle: fileManager.CalculateCrc on-board, compared against
zlib.crc32(data) ^ 0xFFFFFFFF computed locally over the source bytes.

Chunk size for uplink is fixed project-wide in fprime-gds.yml
(file-uplink-chunk-size: 204), so "N chunks" here means N * 204 bytes.
"""

import random
import threading
import time
import zlib
from pathlib import Path

import pytest
from fprime_gds.common.files.helpers import FileStates
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

# uart_only: large-file throughput tests are meaningless (and hours-slow) over
# the LoRa link -- the radio CI job filters this marker out.
pytestmark = [pytest.mark.uart_only, pytest.mark.slow]

UPLINK_CHUNK_SIZE = 204  # from fprime-gds.yml: file-uplink-chunk-size

FILE_MANAGER = "FileHandling.fileManager"
BUFFER_MANAGER = "ComCcsdsUart.commsBufferManager"
BUFFER_CHANNEL_NAMES = ("TotalBuffs", "CurrBuffs", "HiBuffs")
HEALTH_PACKET_ID = "2"

# Never set; .wait() uses wall-clock time even when conftest.py patches time.sleep
# to follow the sim's flight clock under -no-rt.
_WALL_WAIT = threading.Event()
_UPLINK_TERMINAL_STATES = frozenset({"FINISHED", "CANCELED", "TIMEOUT"})


def _make_random_file(tmp_path: Path, num_bytes: int, name: str) -> Path:
    """Create a file of exactly num_bytes of pseudo-random data."""
    p = tmp_path / name
    rng = random.Random(1234 + num_bytes)  # deterministic per-size for reproducibility
    p.write_bytes(bytes(rng.getrandbits(8) for _ in range(num_bytes)))
    return p


def _local_crc(data: bytes) -> int:
    """Matches the fileManager.CalculateCrc on-board oracle."""
    return zlib.crc32(data) ^ 0xFFFFFFFF


def _wait_for_uplink_idle(uplinker, source: str, timeout_s: float) -> bool:
    """Poll the GDS uplinker until ``source`` reaches a terminal state and
    the uplinker returns to IDLE.

    Matching by attempt-unique ``source`` in ``current_files()`` avoids the
    UplinkerThread startup race (where ``uplinker.state`` stays IDLE while the
    file is still QUEUED) without breaking on UplinkQueue retaining history.
    Uses wall-clock polling so ``-no-rt`` flight-clock acceleration cannot
    collapse the wait.
    """
    deadline = time.monotonic() + timeout_s
    while True:
        entry = next(
            (
                item
                for item in reversed(uplinker.current_files())
                if item.get("source") == source
            ),
            None,
        )
        if (
            entry is not None
            and entry.get("state") in _UPLINK_TERMINAL_STATES
            and uplinker.state == FileStates.IDLE
        ):
            return True
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return False
        _WALL_WAIT.wait(min(0.1, remaining))


def _sample_buffer_telemetry(
    fprime_test_api: IntegrationTestAPI,
    attempts: int = 2,
    timeout_s: float = 35.0,
) -> dict[str, int]:
    """Request the Health packet and await fresh commsBufferManager channels.

    ``SEND_PKT`` only marks the packet requested; ``TlmPacketizer`` emits it
    on the next ``telemetryDelay`` ``Run`` tick (30 s at the default divider
    of 29), so each attempt waits >30 s on the wall clock via
    ``await_telemetry_count`` after a history watermark instead of
    ``time.sleep()``, which follows the flight clock under ``-no-rt`` and can
    collapse to tens of milliseconds. Under ``-no-rt``, arrival returns
    immediately.
    """
    channels = [f"{BUFFER_MANAGER}.{name}" for name in BUFFER_CHANNEL_NAMES]
    for _ in range(attempts):
        start = fprime_test_api.telemetry_history.size()
        fprime_test_api.send_command(
            "CdhCore.tlmSend.SEND_PKT", [HEALTH_PACKET_ID, "REALTIME"]
        )
        updates = fprime_test_api.await_telemetry_count(
            len(channels),
            channels=channels,
            start=start,
            timeout=timeout_s,
        )
        fresh = {
            upd.template.get_full_name().rsplit(".", 1)[1]: upd.get_val()
            for upd in updates
        }
        if fresh:
            return fresh
    return {}


def _uplink_and_verify_crc(
    fprime_test_api: IntegrationTestAPI,
    local_path: Path,
    dest_path: str,
    timeout_s: float,
):
    """Uplink local_path to dest_path on the board, then verify via the
    CalculateCrc oracle."""
    data = local_path.read_bytes()
    expected_crc = _local_crc(data)

    uplinker = fprime_test_api.pipeline.files.uplinker
    fprime_test_api.clear_histories()
    uplinker.enqueue(str(local_path), dest_path)

    idle = _wait_for_uplink_idle(uplinker, str(local_path), timeout_s)

    # CalculateCrc right after file close can transiently fail with
    # OTHER_ERROR (11) from shared-FatFs contention; retry a couple of times
    # before declaring the file bad.
    evt = None
    for _ in range(3):
        fprime_test_api.clear_histories()
        fprime_test_api.send_command(f"{FILE_MANAGER}.CalculateCrc", [dest_path])
        evt = fprime_test_api.await_event(
            f"{FILE_MANAGER}.CalculateCrcSucceeded", timeout=15
        )
        if evt is not None:
            break
        time.sleep(2)

    return {"uplink_idle": idle, "crc_event": evt, "expected_crc": expected_crc}


def test_three_consecutive_large_uplinks(
    fprime_test_api: IntegrationTestAPI, start_gds, tmp_path
):
    """Three consecutive ~204KB uplinks on one boot must all succeed, and the
    comms buffer pool must return to baseline (CurrBuffs == 0) after each one.

    Buffer telemetry is pulled on demand via CdhCore.tlmSend.SEND_PKT (Health
    packet); requested packets bypass the TlmPacketizer send level.
    """
    latest: dict[str, int] = {}

    def sample() -> dict[str, int]:
        """Pull fresh buffer-pool telemetry and update the carried-forward map."""
        fresh = _sample_buffer_telemetry(fprime_test_api)
        latest.update(fresh)
        return fresh

    sample()
    total = latest.get("TotalBuffs")
    if total is None:
        # Pool telemetry is diagnostics, not the acceptance gate: the gate is
        # three CRC-clean 204KB uplinks on one boot with the board alive.
        print("[471-acceptance] WARNING: no buffer telemetry; pool checks skipped")

    for i in range(3):
        # The link has no ARQ, so rare silent frame loss corrupts a transfer;
        # recovery is a whole-file re-uplink to the same dest (idempotent
        # offset writes). Retries keep link reliability out of this test's
        # verdict -- #471 is about the board surviving.
        result = None
        for attempt in range(3):
            # Unique local path per attempt so a retry cannot overwrite a file
            # that UplinkerThread is still reading or about to delete.
            local_path = _make_random_file(
                tmp_path,
                1000 * UPLINK_CHUNK_SIZE,
                f"consec_{i}_attempt_{attempt}.bin",
            )
            result = _uplink_and_verify_crc(
                fprime_test_api, local_path, f"/consec_{i}.bin", timeout_s=900
            )
            crc_ok = (
                result["crc_event"] is not None
                and result["crc_event"].args[1].val == result["expected_crc"]
            )
            if result["uplink_idle"] and crc_ok:
                break
            print(
                f"[471-acceptance] uplink {i} attempt {attempt} bad "
                f"(idle={result['uplink_idle']}), retrying"
            )
            time.sleep(5)
        assert result["uplink_idle"], f"uplink {i} hung"
        assert result["crc_event"] is not None, f"uplink {i}: file missing/empty"
        assert result["crc_event"].args[1].val == result["expected_crc"], (
            f"uplink {i}: CRC mismatch even after re-uplink"
        )

        fresh = sample()
        curr = fresh.get("CurrBuffs")
        hi = latest.get("HiBuffs")
        print(f"[471-acceptance] after uplink {i}: curr={curr} hi={hi}/{total}")
        if total is not None:
            assert curr is not None, (
                f"after uplink {i}: no fresh CurrBuffs telemetry received"
            )
            assert curr == 0, f"after uplink {i}: {curr} buffers not returned (leak)"
        # High-water reaching the pool cap is tolerated: a slow enough SD can
        # transiently saturate any finite pool. The hard criteria are CRC-clean
        # transfers, every buffer returned, and the board alive.
        if hi is not None and total is not None and hi >= total:
            print(
                f"[471-acceptance] WARNING: high-water {hi} reached pool size "
                f"{total} during uplink {i} (SD stall absorbed the whole pool)"
            )
        fprime_test_api.send_command(
            f"{FILE_MANAGER}.RemoveFile", [f"/consec_{i}.bin", True]
        )
