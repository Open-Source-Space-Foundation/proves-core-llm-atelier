"""
conftest.py:

Pytest configuration for integration tests.
"""

import csv
import os
import random
import threading
import time

import pytest
from common import FIB_BACKOFF, cmdDispatch, set_radio_recover_fn
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

# After TRANSMIT is first enabled the satellite flushes the event backlog that
# accumulated during boot (while transmit was DISABLED).  Wait this many seconds
# for the burst to subside before clearing histories and starting tests, so that
# command-ack events are not lost in the initial flood.
RADIO_STABILIZE_S = 15

# Session setup budget for bringing up the radio link; every attempt is a
# DIVIDER_PRM_SET, then a TRANSMIT ENABLED that must complete.
RADIO_LINK_BUDGET_S = 60

# How long setup waits for the divider's answer before sending TRANSMIT. Over
# the board's 0.7 s transmit of a full frame plus the aggregator's 0.1 s tick.
DIVIDER_ANSWER_WAIT_S = 3

DIVIDER_SET_EVENT = "ReferenceDeployment.downlinkDelay.DividerSet"


# Hardware that a bare flight control board does not have. When
# --bare-flight-controler-board is passed, tests carrying any of these markers are
# skipped so the suite can run on the board alone.
BARE_FCB_SKIP_MARKERS = {
    "requires_face": "a face board",
    "requires_antenna": "the antenna board and burnwire capacitor",
    "requires_battery": "the battery board with power at the terminals",
    "requires_watchdog_jumper": "the JP6 watchdog jumper bridged",
}


def pytest_collection_modifyitems(
    config: pytest.Config, items: list[pytest.Item]
) -> None:
    """Adjust the collected tests for the current hardware/link configuration.

    1. With --bare-flight-controller-board, skip tests whose markers require add-on
       hardware (face, antenna, battery, or the JP6 watchdog jumper).
       --with-watchdog-jumper keeps the watchdog-jumper tests.
    2. Without --with-camera, skip tests marked requires_camera.
    3. With --with-radio, move the RTC tests to the end of the collection. The
       RTC tests mutate the system clock (TIME_SET to -12 h from now) and the
       teardown resets it to current UTC.  Running them last prevents the
       temporary clock change from racing with the test that immediately follows
       alphabetically (TMP112), which is otherwise flaky on the radio path.
    """
    if config.getoption("--bare-flight-controler-board", default=False):
        skip_markers = dict(BARE_FCB_SKIP_MARKERS)
        if config.getoption("--with-watchdog-jumper", default=False):
            del skip_markers["requires_watchdog_jumper"]
        for item in items:
            needed = [
                description
                for marker, description in skip_markers.items()
                if item.get_closest_marker(marker) is not None
            ]
            if needed:
                item.add_marker(
                    pytest.mark.skip(
                        reason="bare flight control board: requires "
                        + "; ".join(needed)
                    )
                )

    if not config.getoption("--with-camera", default=False):
        for item in items:
            if item.get_closest_marker("requires_camera") is not None:
                item.add_marker(
                    pytest.mark.skip(
                        reason="needs a camera payload: pass --with-camera"
                    )
                )

    if not config.getoption("--with-radio", default=False):
        return

    rtc_items = [i for i in items if "rtc_test" in i.nodeid]
    non_rtc_items = [i for i in items if "rtc_test" not in i.nodeid]
    items[:] = non_rtc_items + rtc_items


def pytest_addoption(parser: pytest.Parser) -> None:
    parser.addoption(
        "--with-radio",
        action="store_true",
        default=False,
        help="Enable radio setup and teardown fixtures for this test run.",
    )
    parser.addoption(
        "--sync-deframer",
        choices=["uart", "lora"],
        default=None,
        help="Which TcSecurityDeframer instance the sequence-number sync test "
        "queries. Defaults to lora when --with-radio is set, uart otherwise. "
        "The radio CI job syncs uart before its UART FORMAT and lora after "
        "the power cycle that follows.",
    )
    parser.addoption(
        "--command-retries",
        type=int,
        default=None,
        help="Override retry count for proves_send_and_assert_command (default: 3 UART, 5 radio).",
    )
    parser.addoption(
        "--bare-flight-controler-board",
        action="store_true",
        default=False,
        help="Skip tests that require add-on hardware (face, antenna, battery, or "
        "the JP6 watchdog jumper) so the suite can run on a bare flight control board.",
    )
    parser.addoption(
        "--with-camera",
        action="store_true",
        default=False,
        help="Run the tests that need a camera payload (requires_camera). The native_sim "
        "board and bare benches have none, so they are skipped by default.",
    )
    parser.addoption(
        "--with-watchdog-jumper",
        action="store_true",
        default=False,
        help="With --bare-flight-controler-board, still run the tests that need the "
        "JP6 watchdog jumper (the native_sim board fakes the external watchdog).",
    )
    parser.addoption(
        "--expect-boot-count",
        type=int,
        default=None,
        help="Boot count that boot_count_test.py expects; the test skips when unset.",
    )
    parser.addoption(
        "--ota-image",
        default=None,
        help="Signed image (zephyr.signed.bin) uplinked by ota_update_test.py; "
        "those tests skip when unset.",
    )
    parser.addoption(
        "--ota-build-id",
        default=None,
        help="Marker expected in CdhCore.version.ProjectVersion while --ota-image is running.",
    )
    parser.addoption(
        "--ota-required",
        action="store_true",
        default=False,
        help="Fail instead of skipping when OTA configuration is unavailable.",
    )


def _flight_sleep(flight_clock_file: str, wall_sleep):
    """Return a time.sleep() that waits on the sim's flight clock (sim/clock_sim.c).

    The tests sleep to let flight time pass ("wait 30 s, then check the boot
    count"). The sim can run faster than real time, so a wall-clock sleep would
    let far more flight time pass than the test asked for.
    """
    clock = os.open(flight_clock_file, os.O_RDONLY)

    def flight_ms() -> int:
        return int.from_bytes(os.pread(clock, 8, 0), "little")

    def sleep(seconds: float) -> None:
        current = flight_ms()
        flight_deadline = current + seconds * 1000
        # Only fall back when the clock stops advancing. Allow at least a
        # second for the next 10 ms tick on a slow or heavily loaded host.
        stall_timeout = max(1.0, seconds)
        stall_deadline = time.monotonic() + stall_timeout
        while current < flight_deadline:
            wall_sleep(0.0005)
            tick = flight_ms()
            if tick > current:
                current = tick
                stall_deadline = time.monotonic() + stall_timeout
            elif time.monotonic() >= stall_deadline:
                break

    return sleep


def pytest_configure(config: pytest.Config) -> None:
    flight_clock_file = os.environ.get("PROVES_FLIGHT_CLOCK_FILE")
    if flight_clock_file:
        time.sleep = _flight_sleep(flight_clock_file, time.sleep)

    explicit = config.getoption("--command-retries", default=None)
    if explicit is not None:
        from common import set_default_retries

        set_default_retries(explicit)
    elif config.getoption("--with-radio", default=False):
        from common import set_default_retries

        set_default_retries(5)


@pytest.fixture(scope="session")
def start_gds(
    request: pytest.FixtureRequest, fprime_test_api_session: IntegrationTestAPI
):
    """Fixture to start GDS before tests and stop after tests

    GDS is used to send commands and receive telemetry/events.
    """
    if request.config.getoption("--with-radio"):
        _establish_radio_link(fprime_test_api_session)
        # Allow the boot-time event backlog to drain before any test commands
        # are issued.  Without this wait the initial burst of queued events can
        # swamp command-ack events and cause the first test assertions to fail.
        time.sleep(RADIO_STABILIZE_S)
        fprime_test_api_session.clear_histories()
        yield
        return

    gds_working = False
    timeout_time = time.time() + 30
    while time.time() < timeout_time:
        try:
            fprime_test_api_session.send_and_assert_command(
                command=f"{cmdDispatch}.CMD_NO_OP"
            )
            gds_working = True
            break
        except Exception:
            time.sleep(1)
    assert gds_working

    yield


def _establish_radio_link(fprime_test_api: IntegrationTestAPI) -> None:
    """Set the downlink divider and enable TRANSMIT, one command at a time.

    Neither LoRa end does carrier sense, and each one stops receiving while it
    transmits, so an uplink frame that lands during a downlink frame is lost.
    Sending DIVIDER, TRANSMIT and NO_OP back to back on the bench lost the
    NO_OP at session start in every failed run, while the board kept running;
    a fixed 6 s retry period then lost the same commands for the whole 30 s
    budget. So: wait for the divider's answer before TRANSMIT, prove the link
    with TRANSMIT's own completion, and back off with jitter between attempts.
    """
    deadline = time.time() + RADIO_LINK_BUDGET_S
    attempt = 0
    while True:
        fprime_test_api.clear_histories()
        try:
            # Set the divider first so the first downlinks after the enable are
            # 2.1 s apart, not 30 s. With TRANSMIT off its answer only comes
            # down after the enable below, so this wait then times out with
            # nothing on the air.
            fprime_test_api.send_command(
                command="ReferenceDeployment.downlinkDelay.DIVIDER_PRM_SET",
                args=[20],
            )
            divider_set = fprime_test_api.await_event(
                DIVIDER_SET_EVENT, args=[20], start=0, timeout=DIVIDER_ANSWER_WAIT_S
            )
            fprime_test_api.send_and_assert_command(
                command="ReferenceDeployment.lora.TRANSMIT",
                args=["ENABLED"],
                timeout=10,
            )
            if divider_set is None:
                assert (
                    fprime_test_api.await_event(
                        DIVIDER_SET_EVENT, args=[20], start=0, timeout=2
                    )
                    is not None
                ), "TRANSMIT completed but the divider was not set"
            return
        except Exception:
            if time.time() >= deadline:
                raise
            base = FIB_BACKOFF[min(attempt, len(FIB_BACKOFF) - 1)]
            time.sleep(base * random.uniform(0.5, 1.5))
            attempt += 1


def _enable_radio(fprime_test_api: IntegrationTestAPI) -> None:
    # Fire-and-forget: the caller's own command retries absorb a lost frame.
    # Session setup uses _establish_radio_link instead.
    fprime_test_api.send_command(
        command="ReferenceDeployment.downlinkDelay.DIVIDER_PRM_SET",
        args=[20],
    )
    fprime_test_api.send_command(
        command="ReferenceDeployment.lora.TRANSMIT", args=["ENABLED"]
    )


@pytest.fixture(autouse=True)
def start_radio(request: pytest.FixtureRequest, fprime_test_api: IntegrationTestAPI):
    """Fixture to start the radio before tests"""
    if not request.config.getoption("--with-radio"):
        return

    _enable_radio(fprime_test_api)

    # Register the link recovery callback so that proves_send_and_assert_command
    # can re-enable TRANSMIT after RADIO_RECOVER_THRESHOLD consecutive failures.
    # The lambda captures fprime_test_api for this test's function scope.
    set_radio_recover_fn(lambda: _enable_radio(fprime_test_api))


@pytest.fixture(autouse=True)
def recover_from_safe_mode(
    request: pytest.FixtureRequest,
    fprime_test_api: IntegrationTestAPI,
    start_gds,
):
    """Best-effort: after each test, if FSW slipped into SAFE_MODE (e.g. low
    voltage brownout from a burnwire-heavy test, or a partial file upload
    triggering SafeModeSequenceFailed), send EXIT_SAFE_MODE so the next test
    doesn't inherit the broken state. Only runs in the radio pass — UART
    tests that exercise mode transitions handle their own cleanup.
    """
    yield
    if not request.config.getoption("--with-radio"):
        return
    try:
        fprime_test_api.clear_histories()
        fprime_test_api.send_and_assert_command(
            "ReferenceDeployment.modeManager.GET_CURRENT_MODE",
            timeout=5,
            max_delay=5,
        )
        evt = fprime_test_api.await_event(
            "ReferenceDeployment.modeManager.CurrentModeReading", timeout=2
        )
        if evt is not None and "SAFE_MODE" in str(evt.args[0].val).upper():
            fprime_test_api.send_command(
                "ReferenceDeployment.modeManager.EXIT_SAFE_MODE"
            )
    except Exception:
        pass


@pytest.fixture(scope="session", autouse=True)
def stop_radio(
    request: pytest.FixtureRequest, fprime_test_api_session: IntegrationTestAPI
):
    """Fixture to stop the radio at the end of the test session"""
    with_radio = request.config.getoption("--with-radio")

    yield

    if not with_radio:
        return

    fprime_test_api_session.send_command(
        command="ReferenceDeployment.lora.TRANSMIT", args=["DISABLED"]
    )


@pytest.fixture(scope="session", autouse=True)
def tlm_sampler(
    request: pytest.FixtureRequest,
    fprime_test_api_session: IntegrationTestAPI,
):
    """Background sampler: log every telemetry update arriving on the radio link
    to a CSV. Lets us correlate link degradation against FSW-side counters
    (cmdDisp.CommandsDispatched/Dropped, lora.BytesSent/LastRssi, comQueue
    depth, etc). Only runs when --with-radio is set. File path overridable
    via TLM_SAMPLE_LOG env var (default: tlm_sample.csv in cwd).
    """
    if not request.config.getoption("--with-radio"):
        yield
        return

    log_path = os.environ.get("TLM_SAMPLE_LOG", "tlm_sample.csv")
    subhist = fprime_test_api_session.get_telemetry_subhistory()
    stop = threading.Event()

    def sample_loop():
        with open(log_path, "w", buffering=1) as fh:
            w = csv.writer(fh)
            w.writerow(["wall_ts", "channel", "value", "fsw_time"])
            while not stop.is_set():
                try:
                    for item in subhist.retrieve_new():
                        tmpl = item.get_template()
                        name = (
                            tmpl.get_full_name()
                            if hasattr(tmpl, "get_full_name")
                            else getattr(tmpl, "name", "?")
                        )
                        w.writerow(
                            [
                                f"{time.time():.3f}",
                                name,
                                item.get_val(),
                                str(item.get_time()),
                            ]
                        )
                except Exception as e:
                    w.writerow([f"{time.time():.3f}", "SAMPLER_ERROR", str(e), ""])
                stop.wait(1.0)

    t = threading.Thread(target=sample_loop, name="tlm_sampler", daemon=True)
    t.start()
    yield
    stop.set()
    t.join(timeout=3)
    fprime_test_api_session.remove_telemetry_subhistory(subhist)


@pytest.fixture(scope="module")
def ota_config(request: pytest.FixtureRequest):
    """Return (--ota-image, --ota-build-id).

    Skips when either is unset so local runs need no OTA setup; --ota-required
    turns the skip into an error for the dedicated CI job, which exists only to
    run these tests and must not pass without them.
    """
    image = request.config.getoption("--ota-image", default=None)
    build_id = request.config.getoption("--ota-build-id", default=None)
    required = request.config.getoption("--ota-required", default=False)
    if not image or not build_id:
        message = (
            "OTA tests require --ota-image=<signed.bin> and --ota-build-id=<marker>"
        )
        if required:
            raise pytest.UsageError(message)
        pytest.skip(message)
    if not os.path.isfile(image):
        message = f"OTA image not found: {image}"
        if required:
            raise pytest.UsageError(message)
        pytest.skip(message)
    return image, build_id
