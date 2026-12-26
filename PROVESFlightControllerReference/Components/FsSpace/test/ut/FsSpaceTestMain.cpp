// ======================================================================
// \title  FsSpaceTestMain.cpp
// \brief  cpp file for FsSpace component test main function
// ======================================================================

#include "FsSpaceTester.hpp"

TEST(Nominal, ConfigureAndValidPathEmitsTelemetry) {
    Components::FsSpaceTester tester;
    tester.testConfigureAndValidPathEmitsTelemetry();
}

TEST(Error, ErrorEmitsThrottledEventAndPreservesTelemetry) {
    Components::FsSpaceTester tester;
    tester.testErrorEmitsThrottledEventAndPreservesTelemetry();
}

TEST(Error, RecoveryClearsThrottleAndResumesTelemetry) {
    Components::FsSpaceTester tester;
    tester.testRecoveryClearsThrottleAndResumesTelemetry();
}

TEST(Assert, ConfigureAndUnconfiguredRunAssert) {
    Components::FsSpaceTester tester;
    tester.testAssertPaths();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
