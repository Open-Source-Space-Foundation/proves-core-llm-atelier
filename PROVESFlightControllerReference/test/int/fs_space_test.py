"""
fs_space_test.py:

Integration tests for FsSpace and the storage rate group that drives it.
"""

from fprime_gds.common.testing_fw.api import IntegrationTestAPI

FILE_SYSTEM_PACKET_ID = "5"
fsSpace = "ReferenceDeployment.fsSpace"


def test_01_free_space_reports_the_mounted_volume(
    fprime_test_api: IntegrationTestAPI, start_gds
):
    """FsSpace reads the volume mounted at /.

    rateGroupStorage is FsSpace's only driver, so these values also show that group runs.
    """
    fprime_test_api.send_command(
        "CdhCore.tlmSend.SEND_PKT", [FILE_SYSTEM_PACKET_ID, "REALTIME"]
    )
    total = fprime_test_api.assert_telemetry(f"{fsSpace}.TotalSpace", timeout=10)
    free = fprime_test_api.assert_telemetry(f"{fsSpace}.FreeSpace", timeout=10)

    assert total.get_val() > 0
    assert 0 < free.get_val() <= total.get_val()
    fprime_test_api.assert_event_count(0, f"{fsSpace}.FreeSpaceReadFailed", start=0)
