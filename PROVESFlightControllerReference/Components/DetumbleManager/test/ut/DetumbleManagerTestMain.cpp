// ======================================================================
// \title  DetumbleManagerTestMain.cpp
// \brief  cpp file for DetumbleManager component test main function
// ======================================================================

#include "DetumbleManagerTester.hpp"

TEST(Nominal, HysteresisPulseIsBounded) {
    Components::DetumbleManagerTester tester;
    tester.testHysteresisPulseIsBounded();
}

TEST(Nominal, BDotUsesTickSpacing) {
    Components::DetumbleManagerTester tester;
    tester.testBDotUsesTickSpacing();
}

TEST(Disable, DisableDuringPulseStopsCoils) {
    Components::DetumbleManagerTester tester;
    tester.testDisableDuringPulseStopsCoils();
}

TEST(Disable, SafeModeDuringPulseStopsCoils) {
    Components::DetumbleManagerTester tester;
    tester.testSafeModeDuringPulseStopsCoils();
}

TEST(Disable, ReEnableStartsWithFreshSamples) {
    Components::DetumbleManagerTester tester;
    tester.testReEnableStartsWithFreshSamples();
}

TEST(Error, FailedStopIsRetried) {
    Components::DetumbleManagerTester tester;
    tester.testFailedStopIsRetried();
}

TEST(Error, StopFailureReportedOncePerCoil) {
    Components::DetumbleManagerTester tester;
    tester.testStopFailureReportedOncePerCoil();
}

TEST(Error, CooldownWaitsForCoilsOff) {
    Components::DetumbleManagerTester tester;
    tester.testCooldownWaitsForCoilsOff();
}

TEST(Error, FailedStartIsReportedAndStopped) {
    Components::DetumbleManagerTester tester;
    tester.testFailedStartIsReportedAndStopped();
}

TEST(Error, MissedReadRestartsSampleSet) {
    Components::DetumbleManagerTester tester;
    tester.testMissedReadRestartsSampleSet();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
