// ======================================================================
// \title  TcSecurityDeframerTestMain.cpp
// \brief  cpp file for TcSecurityDeframer component test main function
// ======================================================================

#include "TcSecurityDeframerTester.hpp"

TEST(Persistence, SetSeqNumPartialSlotFailureHealsOnRun) {
    Components::TcSecurityDeframerTester tester;
    tester.testSetSeqNumPartialSlotFailureHealsOnRun();
}

TEST(Persistence, SetSeqNumPartialSlotFailureHealsOnPrepareForReboot) {
    Components::TcSecurityDeframerTester tester;
    tester.testSetSeqNumPartialSlotFailureHealsOnPrepareForReboot();
}

TEST(Parameters, WindowInvalidThrottleClearsOnValidParam) {
    Components::TcSecurityDeframerTester tester;
    tester.testWindowInvalidThrottleClearsOnValidParam();
}

TEST(Restore, TornFirstUpgradeSlotFallsBackToLegacy) {
    Components::TcSecurityDeframerTester tester;
    tester.testTornFirstUpgradeSlotFallsBackToLegacy();
}

TEST(Restore, NonFileSlotPathTreatedAsCorrupt) {
    Components::TcSecurityDeframerTester tester;
    tester.testNonFileSlotPathTreatedAsCorrupt();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
