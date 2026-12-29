// ======================================================================
// \title  LoadSwitchTester.cpp
// \brief  cpp file for LoadSwitch component test harness implementation class
// ======================================================================

#include "LoadSwitchTester.hpp"

namespace Components {

LoadSwitchTester ::LoadSwitchTester()
    : LoadSwitchGTestBase("LoadSwitchTester", LoadSwitchTester::MAX_HISTORY_SIZE), component("LoadSwitch") {
    this->initComponents();
    this->connectPorts();
}

LoadSwitchTester ::~LoadSwitchTester() {
    this->component.deinit();
}

void LoadSwitchTester ::testTurnOnDrivesPinAndNotifies() {
    this->sendCmd_TURN_ON(0, 1);

    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, LoadSwitchComponentBase::OPCODE_TURN_ON, 1, Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EQ(this->m_pin, Fw::Logic::HIGH);
    ASSERT_from_loadSwitchStateChanged_SIZE(3);
    ASSERT_EVENTS_StatusChanged_SIZE(1);
    ASSERT_EVENTS_StatusChanged(0, Fw::On::ON);
    ASSERT_TLM_IsOn(0, Fw::On::ON);
}

void LoadSwitchTester ::testTurnOffWhenAlreadyOffIsQuiet() {
    this->sendCmd_TURN_OFF(0, 2);

    ASSERT_CMD_RESPONSE(0, LoadSwitchComponentBase::OPCODE_TURN_OFF, 2, Fw::CmdResponse(Fw::CmdResponse::OK));
    // The pin is still written, but nobody is told about a change that did not happen
    ASSERT_from_gpioSet_SIZE(1);
    ASSERT_from_gpioSet(0, Fw::Logic::LOW);
    ASSERT_from_loadSwitchStateChanged_SIZE(0);
    ASSERT_EVENTS_SIZE(0);
}

void LoadSwitchTester ::testMisreadStillDrivesTurnOff() {
    // The real Zephyr GPIO driver reports OP_OK even when its read fails, and a failed read comes back LOW.
    // Turn the switch on first, then misread LOW on turnOff: the pin must still be driven low, subscribers
    // must be notified so face sensor managers deinit cleanly, and StatusChanged/IsOn must report OFF.
    this->invoke_to_turnOn(0);
    ASSERT_EQ(this->m_pin, Fw::Logic::HIGH);
    this->clearHistory();
    this->m_misreadLow = true;

    this->invoke_to_turnOff(0);

    ASSERT_EQ(this->m_pin, Fw::Logic::LOW);
    ASSERT_from_gpioSet_SIZE(1);
    ASSERT_from_gpioSet(0, Fw::Logic::LOW);
    ASSERT_from_loadSwitchStateChanged_SIZE(3);
    for (U32 i = 0; i < 3; i++) {
        ASSERT_from_loadSwitchStateChanged(i, Fw::On::OFF);
    }
    ASSERT_EVENTS_StatusChanged_SIZE(1);
    ASSERT_EVENTS_StatusChanged(0, Fw::On::OFF);
    ASSERT_TLM_IsOn_SIZE(1);
    ASSERT_TLM_IsOn(0, Fw::On::OFF);
}

void LoadSwitchTester ::testFailedReadStillDrivesTurnOff() {
    // The pin is on, but the driver cannot read it back (it would have read as the default LOW before the fix)
    this->m_pin = Fw::Logic::HIGH;
    this->m_readStatus = Drv::GpioStatus::UNKNOWN_ERROR;

    // ModeManager's safe-mode entry uses the port, not the command
    this->invoke_to_turnOff(0);

    ASSERT_EQ(this->m_pin, Fw::Logic::LOW);
    ASSERT_from_gpioSet_SIZE(1);
    ASSERT_from_gpioSet(0, Fw::Logic::LOW);
    ASSERT_from_loadSwitchStateChanged_SIZE(3);
    ASSERT_EVENTS_StateReadFailed_SIZE(1);
    ASSERT_EVENTS_StateReadFailed(0, Drv::GpioStatus::UNKNOWN_ERROR);
    ASSERT_EVENTS_StatusChanged(0, Fw::On::OFF);
    ASSERT_TLM_IsOn(0, Fw::On::OFF);

    // The command path drives the pin as well and succeeds, because the write did
    this->clearHistory();
    this->m_pin = Fw::Logic::HIGH;
    this->sendCmd_TURN_OFF(0, 3);
    ASSERT_EQ(this->m_pin, Fw::Logic::LOW);
    ASSERT_CMD_RESPONSE(0, LoadSwitchComponentBase::OPCODE_TURN_OFF, 3, Fw::CmdResponse(Fw::CmdResponse::OK));
}

void LoadSwitchTester ::testFailedWriteFailsCommand() {
    this->m_writeStatus = Drv::GpioStatus::NOT_OPENED;

    this->sendCmd_TURN_ON(0, 4);

    ASSERT_CMD_RESPONSE(0, LoadSwitchComponentBase::OPCODE_TURN_ON, 4,
                        Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));
    ASSERT_EVENTS_StateWriteFailed_SIZE(1);
    ASSERT_EVENTS_StateWriteFailed(0, Fw::On::ON, Drv::GpioStatus::NOT_OPENED);
    // Nobody is told the switch is on, and no ON state is reported
    ASSERT_from_loadSwitchStateChanged_SIZE(0);
    ASSERT_EVENTS_StatusChanged_SIZE(0);
    ASSERT_TLM_IsOn_SIZE(0);
}

void LoadSwitchTester ::testFailedReadFailsGetIsOn() {
    this->m_readStatus = Drv::GpioStatus::NOT_OPENED;

    this->sendCmd_GET_IS_ON(0, 5);

    ASSERT_CMD_RESPONSE(0, LoadSwitchComponentBase::OPCODE_GET_IS_ON, 5,
                        Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));
    ASSERT_EVENTS_StateReadFailed_SIZE(1);
    ASSERT_EVENTS_IsOn_SIZE(0);
}

Drv::GpioStatus LoadSwitchTester ::from_gpioGet_handler(FwIndexType portNum, Fw::Logic& state) {
    this->pushFromPortEntry_gpioGet(state);
    if (this->m_readStatus == Drv::GpioStatus::OP_OK) {
        state = this->m_misreadLow ? Fw::Logic(Fw::Logic::LOW) : this->m_pin;
    }
    return this->m_readStatus;
}

Drv::GpioStatus LoadSwitchTester ::from_gpioSet_handler(FwIndexType portNum, const Fw::Logic& state) {
    this->pushFromPortEntry_gpioSet(state);
    if (this->m_writeStatus == Drv::GpioStatus::OP_OK) {
        this->m_pin = state;
    }
    return this->m_writeStatus;
}

}  // namespace Components
