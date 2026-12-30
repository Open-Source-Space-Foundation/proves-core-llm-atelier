// ======================================================================
// \title  BurnwireTester.cpp
// \brief  cpp file for Burnwire component test harness implementation class
// ======================================================================

#include "BurnwireTester.hpp"

#include <chrono>

namespace Components {

BurnwireTester ::BurnwireTester()
    : BurnwireGTestBase("BurnwireTester", BurnwireTester::MAX_HISTORY_SIZE), component("Burnwire") {
    this->initComponents();
    this->connectPorts();
    this->component.loadParameters();
}

BurnwireTester ::~BurnwireTester() {
    if (this->m_tickThread.joinable()) {
        this->m_tickThread.join();
    }
}

void BurnwireTester ::testSafetyTimerEndsBurn() {
    this->sendCmd_START_BURNWIRE(0, 1);
    ASSERT_CMD_RESPONSE(0, BurnwireComponentBase::OPCODE_START_BURNWIRE, 1, Fw::CmdResponse::OK);
    ASSERT_from_gpioSet_SIZE(0);

    this->invoke_to_schedIn(0, 0);
    ASSERT_EQ(this->m_level[0], Fw::Logic::HIGH);
    ASSERT_EQ(this->m_level[1], Fw::Logic::HIGH);

    // SAFETY_TIMER defaults to 10 ticks
    for (U32 tick = 2; tick <= 10; tick++) {
        this->invoke_to_schedIn(0, 0);
    }
    ASSERT_EQ(this->m_level[0], Fw::Logic::LOW);
    ASSERT_EQ(this->m_level[1], Fw::Logic::LOW);
}

void BurnwireTester ::testTickDuringStopLeavesPinsLow() {
    this->sendCmd_START_BURNWIRE(0, 1);

    this->m_tickOnNextLow = true;
    this->sendCmd_STOP_BURNWIRE(0, 2);
    if (this->m_tickThread.joinable()) {
        this->m_tickThread.join();
    }
    ASSERT_TRUE(this->m_tickDone);

    EXPECT_EQ(this->m_level[0], Fw::Logic::LOW);
    EXPECT_EQ(this->m_level[1], Fw::Logic::LOW);

    // Later ticks must not leave a pin high either: the safety timer is the only other way the pin goes low
    for (U32 tick = 0; tick < 20; tick++) {
        this->invoke_to_schedIn(0, 0);
    }
    EXPECT_EQ(this->m_level[0], Fw::Logic::LOW);
    EXPECT_EQ(this->m_level[1], Fw::Logic::LOW);
}

Drv::GpioStatus BurnwireTester ::from_gpioSet_handler(FwIndexType portNum, const Fw::Logic& state) {
    this->pushFromPortEntry_gpioSet(state);
    this->m_level[portNum] = state;
    if (state == Fw::Logic::LOW && this->m_tickOnNextLow.exchange(false)) {
        // Stand in for the 1 Hz rate group preempting the command thread here. Give the tick time to run; if the
        // component holds a lock, the tick waits for it and runs after the stop instead.
        this->m_tickThread = std::thread([this] {
            this->invoke_to_schedIn(0, 0);
            this->m_tickDone = true;
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (!this->m_tickDone && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return Drv::GpioStatus::OP_OK;
}

}  // namespace Components
