// ======================================================================
// \title  FsSpaceTester.cpp
// \brief  cpp file for FsSpace component test harness implementation class
// ======================================================================

#include "FsSpaceTester.hpp"

namespace Components {

namespace {

constexpr const char* kInvalidPath = "/nonexistent_proves_fs_space_test_path";

}  // namespace

// ----------------------------------------------------------------------
// Construction and destruction
// ----------------------------------------------------------------------

FsSpaceTester ::FsSpaceTester()
    : FsSpaceGTestBase("FsSpaceTester", FsSpaceTester::MAX_HISTORY_SIZE), component("FsSpace") {
    this->initComponents();
    this->connectPorts();
}

FsSpaceTester ::~FsSpaceTester() {
    this->component.deinit();
}

// ----------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------

void FsSpaceTester ::testConfigureAndValidPathEmitsTelemetry() {
    // Mutate the caller buffer after configure() to verify FsSpace owns a copy of the path.
    char pathBuf[16] = ".";
    this->component.configure(pathBuf);
    pathBuf[0] = 'X';
    pathBuf[1] = '\0';

    this->invoke_to_run(0, 0);

    ASSERT_EVENTS_SIZE(0);
    ASSERT_TLM_SIZE(2);
    ASSERT_TLM_TotalSpace_SIZE(1);
    ASSERT_TLM_FreeSpace_SIZE(1);

    const FwSizeType total = this->tlmHistory_TotalSpace->at(0).arg;
    const FwSizeType free = this->tlmHistory_FreeSpace->at(0).arg;
    ASSERT_GT(total, static_cast<FwSizeType>(0));
    ASSERT_LE(free, total);
}

void FsSpaceTester ::testErrorEmitsThrottledEventAndPreservesTelemetry() {
    this->component.configure(".");
    this->invoke_to_run(0, 0);
    ASSERT_TLM_SIZE(2);
    this->clearHistory();

    this->component.configure(kInvalidPath);
    this->invoke_to_run(0, 0);

    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_FreeSpaceReadFailed_SIZE(1);
    ASSERT_EVENTS_FreeSpaceReadFailed(0, kInvalidPath, Os::FileSystemStatus::DOESNT_EXIST);
    ASSERT_TLM_SIZE(0);

    // Second consecutive failure is suppressed by throttle 1 and still preserves telemetry.
    this->invoke_to_run(0, 0);
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_FreeSpaceReadFailed_SIZE(1);
    ASSERT_TLM_SIZE(0);
}

void FsSpaceTester ::testRecoveryClearsThrottleAndResumesTelemetry() {
    this->component.configure(kInvalidPath);
    this->invoke_to_run(0, 0);
    this->invoke_to_run(0, 0);
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_FreeSpaceReadFailed_SIZE(1);
    ASSERT_TLM_SIZE(0);

    // Recovery emits telemetry again and clears the event throttle.
    this->component.configure(".");
    this->clearHistory();
    this->invoke_to_run(0, 0);
    ASSERT_EVENTS_SIZE(0);
    ASSERT_TLM_SIZE(2);
    ASSERT_TLM_TotalSpace_SIZE(1);
    ASSERT_TLM_FreeSpace_SIZE(1);
    ASSERT_GT(this->tlmHistory_TotalSpace->at(0).arg, static_cast<FwSizeType>(0));
    ASSERT_LE(this->tlmHistory_FreeSpace->at(0).arg, this->tlmHistory_TotalSpace->at(0).arg);

    // A subsequent failure logs FreeSpaceReadFailed again because recovery cleared the throttle.
    this->component.configure(kInvalidPath);
    this->clearHistory();
    this->invoke_to_run(0, 0);
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_FreeSpaceReadFailed_SIZE(1);
    ASSERT_EVENTS_FreeSpaceReadFailed(0, kInvalidPath, Os::FileSystemStatus::DOESNT_EXIST);
    ASSERT_TLM_SIZE(0);
}

void FsSpaceTester ::testAssertPaths() {
    ASSERT_DEATH_IF_SUPPORTED(this->invoke_to_run(0, 0), "FsSpace.cpp");
    ASSERT_DEATH_IF_SUPPORTED(this->component.configure(nullptr), "FsSpace.cpp");
    ASSERT_DEATH_IF_SUPPORTED(this->component.configure(""), "FsSpace.cpp");
}

}  // namespace Components
