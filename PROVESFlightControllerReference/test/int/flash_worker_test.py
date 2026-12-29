"""
flash_worker_test.py:

FlashWorker status reporting for UPDATE_IMAGE_FROM. No test boots the image:
each ends with PREPARE_UPDATE, which erases slot1 again.

Only test_image_that_fits_is_written runs on a board. The failure tests need a
file larger than slot1, which they build with AppendFile. On a board's SD card
an append of about 100 KiB stalls the flight software until the watchdog resets
it (bench run 51554227719), so those tests run on native_sim only.
"""

import os
import tempfile

import pytest
from common import (
    FILE_MANAGER,
    PREPARE_TIMEOUT_S,
    UPDATE_TIMEOUT_S,
    UPDATER,
    WORKER,
    apply_uart_only_repeater,
    assert_uplink_chunk,
    onboard_crc,
    proves_send_and_assert_command,
    restore_default_repeater,
    uplink_uart,
)
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = pytest.mark.uart_only

SEED_BYTES = 8 * 1024
FILE_RECEIVED = "FileHandling.fileUplink.FileReceived"

# make sim-test and sim/proof.sh set this; a board run does not.
sim_only = pytest.mark.skipif(
    not os.environ.get("PROVES_FLIGHT_CLOCK_FILE"),
    reason="builds a >1 MiB file with AppendFile, which trips the watchdog on a board",
)
# slot1 is 1 MiB on flight boards and native_sim.
SLOT_BYTES = 1024 * 1024


def _uplink(api: IntegrationTestAPI, local: str, dest: str) -> None:
    """Uplink ``local`` and wait for the board to report the whole file received."""
    api.clear_histories()
    assert uplink_uart(api, local, dest, 120), f"uplink of {dest} stalled"
    received = api.await_event(FILE_RECEIVED, args=[dest], start=0, timeout=30)
    assert received is not None, f"board sent no FileReceived for {dest}"


def _prepare(api: IntegrationTestAPI) -> None:
    proves_send_and_assert_command(api, f"{UPDATER}.PREPARE_UPDATE")
    api.assert_event(f"{UPDATER}.PrepareUpdateSucceeded", timeout=PREPARE_TIMEOUT_S)


def _cleanup(api: IntegrationTestAPI, paths: list[str]) -> None:
    """Remove test files, erase slot1, and restore downlinkRepeater without hiding a test failure."""
    for path in paths:
        try:
            api.send_command(f"{FILE_MANAGER}.RemoveFile", [path, "true"])
        except Exception as err:
            print(f"flash_worker_test cleanup failed removing {path}: {err}")
    try:
        _prepare(api)
    except Exception as err:
        print(f"flash_worker_test cleanup failed erasing slot1: {err}")
    try:
        restore_default_repeater(api)
    except Exception as err:
        print(f"flash_worker_test cleanup failed restoring downlinkRepeater: {err}")


@pytest.fixture
def oversize_image(fprime_test_api: IntegrationTestAPI, start_gds):
    """Build a file larger than slot1 on the board and yield (path, crc).

    Uplinks a small seed twice, then grows the copies by appending each to the
    other, so the uplink stays short.
    """
    api = fprime_test_api
    assert_uplink_chunk(api)
    tag = os.getpid() % 100000
    a, b = f"/fwa{tag}.bin", f"/fwb{tag}.bin"
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tmp:
        tmp.write(os.urandom(SEED_BYTES))
        seed = tmp.name
    try:
        apply_uart_only_repeater(api)
        for dest in (a, b):
            _uplink(api, seed, dest)
        sizes = {a: SEED_BYTES, b: SEED_BYTES}
        src, dst = b, a
        while max(sizes.values()) <= SLOT_BYTES:
            proves_send_and_assert_command(
                api, f"{FILE_MANAGER}.AppendFile", args=[src, dst], retries=1
            )
            sizes[dst] += sizes[src]
            src, dst = dst, src
        big = src
        crc = onboard_crc(api, big)
        assert crc is not None, f"no on-board CRC for {big}"
        yield big, crc
    finally:
        os.unlink(seed)
        _cleanup(api, [a, b])


@sim_only
def test_flash_write_failure_fails_the_update(
    fprime_test_api: IntegrationTestAPI, oversize_image
):
    """An image that overflows slot1 fails the update instead of reporting success."""
    api = fprime_test_api
    big, crc = oversize_image
    api.clear_histories()
    _prepare(api)
    api.clear_histories()
    api.send_command(f"{UPDATER}.UPDATE_IMAGE_FROM", [big, str(crc)])
    api.assert_event(f"{WORKER}.FlashWriteFailed", timeout=UPDATE_TIMEOUT_S)
    api.assert_event(f"{UPDATER}.UpdateFailed", timeout=30)
    api.assert_event_count(0, f"{UPDATER}.UpdateSucceeded", start=0)


@sim_only
def test_crc_mismatch_stops_before_the_write_loop(
    fprime_test_api: IntegrationTestAPI, oversize_image
):
    """A wrong CRC fails the update at once, without walking the file in 5 ms steps."""
    api = fprime_test_api
    big, crc = oversize_image
    api.clear_histories()
    _prepare(api)
    api.clear_histories()
    api.send_command(f"{UPDATER}.UPDATE_IMAGE_FROM", [big, str(crc ^ 0xFFFFFFFF)])
    # start=0: both events can land in one GDS read, and the default start skips history.
    mismatch = api.await_event(
        f"{WORKER}.ImageFileCrcMismatch", start=0, timeout=UPDATE_TIMEOUT_S
    )
    assert mismatch is not None, "expected ImageFileCrcMismatch on wrong-CRC update"
    failed = api.await_event(f"{UPDATER}.UpdateFailed", start=0, timeout=60)
    assert failed is not None, "expected UpdateFailed after ImageFileCrcMismatch"
    # The old loop slept 5 ms per 512 B chunk: about 11 s of flight time for this file.
    lag = failed.time.get_float() - mismatch.time.get_float()
    assert lag < 1.0, f"UpdateFailed came {lag:.1f} s after ImageFileCrcMismatch"


def test_image_that_fits_is_written(fprime_test_api: IntegrationTestAPI, start_gds):
    """A file that fits slot1, with the right CRC, still reports UpdateSucceeded."""
    api = fprime_test_api
    assert_uplink_chunk(api)
    dest = f"/fwok{os.getpid() % 100000}.bin"
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tmp:
        tmp.write(os.urandom(SEED_BYTES + 100))
        local = tmp.name
    try:
        apply_uart_only_repeater(api)
        _uplink(api, local, dest)
        crc = onboard_crc(api, dest)
        assert crc is not None, f"no on-board CRC for {dest}"
        api.clear_histories()
        _prepare(api)
        api.clear_histories()
        api.send_command(f"{UPDATER}.UPDATE_IMAGE_FROM", [dest, str(crc)])
        api.assert_event(f"{UPDATER}.UpdateSucceeded", timeout=UPDATE_TIMEOUT_S)
    finally:
        os.unlink(local)
        _cleanup(api, [dest])
