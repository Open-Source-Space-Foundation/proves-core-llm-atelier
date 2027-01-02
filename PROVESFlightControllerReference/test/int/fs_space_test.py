"""
fs_space_test.py:

Integration tests for FsSpace and the storage rate group that drives it.
"""

import pytest
from common import proves_send_and_assert_command
from fprime_gds.common.testing_fw.api import IntegrationTestAPI

FILE_SYSTEM_PACKET_ID = "5"
TLM_DIVIDER_DEFAULT = 29
fsSpace = "ReferenceDeployment.fsSpace"
telemetryDelay = "ReferenceDeployment.telemetryDelay"


@pytest.mark.uart_only
def test_01_free_space_reports_the_mounted_volume(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """FsSpace reads the volume mounted at /.

    rateGroupStorage is FsSpace's only driver, so these values also show that group runs.
    """
    try:
        # The packetizer releases a requested packet on its next run; DIVIDER 0 runs it every second
        proves_send_and_assert_command(
            fprime_test_api, f"{telemetryDelay}.DIVIDER_PRM_SET", [0]
        )
        fprime_test_api.clear_histories()
        proves_send_and_assert_command(
            fprime_test_api,
            "CdhCore.tlmSend.SEND_PKT",
            [FILE_SYSTEM_PACKET_ID, "REALTIME"],
        )
        total = fprime_test_api.assert_telemetry(f"{fsSpace}.TotalSpace", timeout=10)
        free = fprime_test_api.assert_telemetry(f"{fsSpace}.FreeSpace", timeout=10)

        assert total.get_val() > 0
        assert 0 < free.get_val() <= total.get_val()
        fprime_test_api.assert_event_count(0, f"{fsSpace}.FreeSpaceReadFailed", start=0)
    finally:
        proves_send_and_assert_command(
            fprime_test_api,
            f"{telemetryDelay}.DIVIDER_PRM_SET",
            [TLM_DIVIDER_DEFAULT],
        )
