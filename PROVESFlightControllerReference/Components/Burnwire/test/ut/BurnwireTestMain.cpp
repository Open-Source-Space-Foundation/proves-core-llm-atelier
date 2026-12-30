// ======================================================================
// \title  BurnwireTestMain.cpp
// \brief  cpp file for Burnwire component test main function
// ======================================================================

#include "BurnwireTester.hpp"

TEST(Nominal, SafetyTimerEndsBurn) {
    Components::BurnwireTester tester;
    tester.testSafetyTimerEndsBurn();
}

TEST(Concurrency, TickDuringStopLeavesPinsLow) {
    Components::BurnwireTester tester;
    tester.testTickDuringStopLeavesPinsLow();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
