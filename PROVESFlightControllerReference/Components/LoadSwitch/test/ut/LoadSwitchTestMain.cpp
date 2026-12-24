// ======================================================================
// \title  LoadSwitchTestMain.cpp
// \brief  cpp file for LoadSwitch component test main function
// ======================================================================

#include "LoadSwitchTester.hpp"

TEST(Nominal, TurnOnDrivesPinAndNotifies) {
    Components::LoadSwitchTester tester;
    tester.testTurnOnDrivesPinAndNotifies();
}

TEST(Nominal, TurnOffWhenAlreadyOffIsQuiet) {
    Components::LoadSwitchTester tester;
    tester.testTurnOffWhenAlreadyOffIsQuiet();
}

TEST(Error, FailedReadStillDrivesTurnOff) {
    Components::LoadSwitchTester tester;
    tester.testFailedReadStillDrivesTurnOff();
}

TEST(Error, MisreadStillDrivesTurnOff) {
    Components::LoadSwitchTester tester;
    tester.testMisreadStillDrivesTurnOff();
}

TEST(Error, FailedWriteFailsCommand) {
    Components::LoadSwitchTester tester;
    tester.testFailedWriteFailsCommand();
}

TEST(Error, FailedReadFailsGetIsOn) {
    Components::LoadSwitchTester tester;
    tester.testFailedReadFailsGetIsOn();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
