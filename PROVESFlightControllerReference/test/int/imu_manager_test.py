"""
imu_manager_test.py:

Integration tests for the IMU Manager component.
"""

import os

import pytest
from common import cmdDispatch, proves_send_and_assert_command
from fprime_gds.common.data_types.event_data import EventData
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

imuManager = "ReferenceDeployment.imuManager"

# The native_sim sensor files sit next to the flight clock file (sim/README.md, "Script the sensors").
_flight_clock_file = os.environ.get("PROVES_FLIGHT_CLOCK_FILE")
SIM_RUN_DIR = os.path.dirname(_flight_clock_file) if _flight_clock_file else None


def test_01_get_acceleration(fprime_test_api: IntegrationTestAPI, start_gds):
    """Test that we can get Acceleration via command and event"""
    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{imuManager}.GET_ACCELERATION",
    )

    result: EventData = fprime_test_api.assert_event(
        f"{imuManager}.AccelerationData", timeout=3
    )

    x = result.args[0].val
    y = result.args[1].val
    z = result.args[2].val

    assert any(val != 0 for val in (x, y, z)), (
        f"Acceleration reading should have at least one non-zero component: x={x}, y={y}, z={z}"
    )


def test_02_get_angular_velocity(fprime_test_api: IntegrationTestAPI, start_gds):
    """Test that we can get AngularVelocity via command and event"""
    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{imuManager}.GET_ANGULAR_VELOCITY",
    )

    result: EventData = fprime_test_api.assert_event(
        f"{imuManager}.AngularVelocityData", timeout=3
    )

    x = result.args[0].val
    y = result.args[1].val
    z = result.args[2].val

    assert any(val != 0 for val in (x, y, z)), (
        f"AngularVelocity reading should have at least one non-zero component: x={x}, y={y}, z={z}"
    )


def test_03_get_magnetic_field(fprime_test_api: IntegrationTestAPI, start_gds):
    """Test that we can get MagneticField via command and event"""
    fprime_test_api.clear_histories()

    proves_send_and_assert_command(
        fprime_test_api,
        f"{imuManager}.GET_MAGNETIC_FIELD",
    )

    result: EventData = fprime_test_api.assert_event(
        f"{imuManager}.MagneticFieldData", timeout=3
    )

    x = result.args[0].val
    y = result.args[1].val
    z = result.args[2].val

    assert any(val != 0 for val in (x, y, z)), (
        f"MagneticField reading should have at least one non-zero component: x={x}, y={y}, z={z}"
    )


@pytest.mark.skipif(
    SIM_RUN_DIR is None, reason="needs the native_sim sensor files to fail a read"
)
@pytest.mark.parametrize(
    "command, sensor_file, failed_event, data_event",
    [
        (
            "GET_ACCELERATION",
            "lsm6dso.txt",
            "AccelerationReadFailed",
            "AccelerationData",
        ),
        (
            "GET_ANGULAR_VELOCITY",
            "lsm6dso.txt",
            "AngularVelocityReadFailed",
            "AngularVelocityData",
        ),
        (
            "GET_MAGNETIC_FIELD",
            "lis2mdl.txt",
            "MagneticFieldReadFailed",
            "MagneticFieldData",
        ),
    ],
)
def test_04_failed_read_is_reported(
    fprime_test_api: IntegrationTestAPI,
    start_gds,
    command: str,
    sensor_file: str,
    failed_event: str,
    data_event: str,
):
    """A failed sensor fetch fails the command and reports the error instead of the last sample"""
    path = os.path.join(SIM_RUN_DIR, sensor_file)
    staging = os.path.join(SIM_RUN_DIR, f".{sensor_file}")
    with open(staging, "w", encoding="utf-8") as f:
        f.write("fetch-error\n")
    os.replace(staging, path)
    try:
        fprime_test_api.clear_histories()
        fprime_test_api.send_command(f"{imuManager}.{command}")
        fprime_test_api.assert_event(f"{cmdDispatch}.OpCodeError", timeout=5)
        fprime_test_api.assert_event(f"{imuManager}.{failed_event}", start=0, timeout=3)
        fprime_test_api.assert_event_count(0, f"{imuManager}.{data_event}")
    finally:
        os.remove(path)

    # The next read after the bus recovers succeeds again
    proves_send_and_assert_command(fprime_test_api, f"{imuManager}.{command}")
    fprime_test_api.assert_event(f"{imuManager}.{data_event}", timeout=3)
