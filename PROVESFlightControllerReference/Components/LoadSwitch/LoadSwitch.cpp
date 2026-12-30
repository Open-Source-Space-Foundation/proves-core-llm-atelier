// ======================================================================
// \title  LoadSwitch.cpp
// \author Moises, sarah
// \brief  cpp file for LoadSwitch component implementation class
// ======================================================================

#include "PROVESFlightControllerReference/Components/LoadSwitch/LoadSwitch.hpp"

namespace Components {

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

LoadSwitch ::LoadSwitch(const char* const compName) : LoadSwitchComponentBase(compName) {}

LoadSwitch ::~LoadSwitch() {}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void LoadSwitch ::turnOn_handler(FwIndexType portNum) {
    this->setLoadSwitchState(Fw::On::ON);
}

void LoadSwitch ::turnOff_handler(FwIndexType portNum) {
    this->setLoadSwitchState(Fw::On::OFF);
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void LoadSwitch ::TURN_ON_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    const Fw::Success result = this->setLoadSwitchState(Fw::On::ON);
    this->cmdResponse_out(opCode, cmdSeq,
                          result == Fw::Success::SUCCESS ? Fw::CmdResponse::OK : Fw::CmdResponse::EXECUTION_ERROR);
}

void LoadSwitch ::TURN_OFF_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    const Fw::Success result = this->setLoadSwitchState(Fw::On::OFF);
    this->cmdResponse_out(opCode, cmdSeq,
                          result == Fw::Success::SUCCESS ? Fw::CmdResponse::OK : Fw::CmdResponse::EXECUTION_ERROR);
}

void LoadSwitch ::GET_IS_ON_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    Fw::On state = Fw::On::OFF;
    if (this->getLoadSwitchState(state) != Fw::Success::SUCCESS) {
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    this->log_ACTIVITY_LO_IsOn(state);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

// ----------------------------------------------------------------------
// Private helper methods
// ----------------------------------------------------------------------

Fw::Success LoadSwitch ::setLoadSwitchState(Fw::On state) {
    // The pin is always driven: a read that fails, or that a driver misreports, must never skip a TURN_OFF.
    // Subscribers, the event and telemetry hear about a change whenever the read fails, disagrees with the
    // requested state, or disagrees with the last commanded state (catching drivers that report OP_OK + LOW
    // on an I2C read failure while the switch is actually ON).
    Fw::On current = Fw::On::OFF;
    const bool readFailed = this->getLoadSwitchState(current) != Fw::Success::SUCCESS;
    const bool changing = readFailed || current != state || (this->m_stateKnown && this->m_lastState != state);

    // Set the GPIO high before notification on ON
    if (state == Fw::On::ON && !this->driveGpio(Fw::Logic::HIGH)) {
        return Fw::Success::FAILURE;
    }

    if (changing) {
        for (FwIndexType i = 0; i < this->getNum_loadSwitchStateChanged_OutputPorts(); i++) {
            if (!this->isConnected_loadSwitchStateChanged_OutputPort(i)) {
                continue;
            }
            this->loadSwitchStateChanged_out(i, state);
        }
    }

    // Set the GPIO low after notification on OFF
    if (state == Fw::On::OFF && !this->driveGpio(Fw::Logic::LOW)) {
        return Fw::Success::FAILURE;
    }

    this->m_stateKnown = true;
    this->m_lastState = state;

    if (changing) {
        this->log_ACTIVITY_HI_StatusChanged(state);
        this->tlmWrite_IsOn(state);
    }
    return Fw::Success::SUCCESS;
}

bool LoadSwitch ::driveGpio(Fw::Logic level) {
    const Drv::GpioStatus status = this->gpioSet_out(0, level);
    if (status != Drv::GpioStatus::OP_OK) {
        this->log_WARNING_HI_StateWriteFailed(level == Fw::Logic::HIGH ? Fw::On::ON : Fw::On::OFF, status);
        return false;
    }
    return true;
}

Fw::Success LoadSwitch ::getLoadSwitchState(Fw::On& state) {
    Fw::Logic level = Fw::Logic::LOW;
    const Drv::GpioStatus status = this->gpioGet_out(0, level);
    if (status != Drv::GpioStatus::OP_OK) {
        this->log_WARNING_HI_StateReadFailed(status);
        return Fw::Success::FAILURE;
    }
    state = (level == Fw::Logic::HIGH) ? Fw::On::ON : Fw::On::OFF;
    return Fw::Success::SUCCESS;
}

}  // namespace Components
