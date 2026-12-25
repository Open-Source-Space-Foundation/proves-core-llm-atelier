"""
camera_handler_test.py:

Integration tests for the CameraHandler component. They need the camera payload on
face 4, so they run only with --with-camera.
"""

import time

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

pytestmark = [pytest.mark.requires_camera]

cameraHandler = "ReferenceDeployment.cameraHandler"
CAMERA_DEBUG_PACKET_ID = 14
TLM_DIVIDER_DEFAULT = 29


@pytest.fixture(autouse=True)
def setup_test(fprime_test_api: IntegrationTestAPI, start_gds):
    """Power the camera for each test, then power it off"""
    proves_send_and_assert_command(
        fprime_test_api,
        "ReferenceDeployment.face4LoadSwitch.TURN_ON",
    )
    time.sleep(5)  # Wait for the camera to boot
    fprime_test_api.clear_histories()
    yield
    proves_send_and_assert_command(
        fprime_test_api,
        "ReferenceDeployment.face4LoadSwitch.TURN_OFF",
    )


def test_01_ping(fprime_test_api: IntegrationTestAPI, start_gds):
    """The camera answers a PING"""
    proves_send_and_assert_command(fprime_test_api, f"{cameraHandler}.PING")
    fprime_test_api.assert_event(f"{cameraHandler}.PongReceived", start=0, timeout=10)


def test_02_take_image(fprime_test_api: IntegrationTestAPI, start_gds):
    """A TAKE_IMAGE transfer runs to completion and the receiver returns to idle"""
    proves_send_and_assert_command(fprime_test_api, f"{cameraHandler}.TAKE_IMAGE")
    started = fprime_test_api.assert_event(
        f"{cameraHandler}.ImageTransferStarted", start=0, timeout=10
    )
    expected_size = started.get_args()[0].val
    complete = fprime_test_api.assert_event(
        f"{cameraHandler}.ImageTransferComplete", start=0, timeout=120
    )
    assert complete.get_args()[1].val == expected_size
    fprime_test_api.clear_histories()
    try:
        # Lower telemetryDelay divider so SEND_PKT flushes on the next 1 Hz tick
        # instead of waiting up to 30 s, and clear_histories() above ensures we
        # do not match a pre-transfer IsReceiving=False sample.
        proves_send_and_assert_command(
            fprime_test_api,
            "ReferenceDeployment.telemetryDelay.DIVIDER_PRM_SET",
            [0],
        )
        proves_send_and_assert_command(
            fprime_test_api,
            "CdhCore.tlmSend.SEND_PKT",
            [CAMERA_DEBUG_PACKET_ID, "REALTIME"],
        )
        fprime_test_api.assert_telemetry(
            f"{cameraHandler}.IsReceiving", value=False, start=0, timeout=10
        )
    finally:
        proves_send_and_assert_command(
            fprime_test_api,
            "ReferenceDeployment.telemetryDelay.DIVIDER_PRM_SET",
            [TLM_DIVIDER_DEFAULT],
        )
