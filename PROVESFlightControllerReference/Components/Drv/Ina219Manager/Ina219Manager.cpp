// ======================================================================
// \title  Ina219Manager.cpp
// \brief  cpp file for Ina219Manager component implementation class
// ======================================================================

#include "PROVESFlightControllerReference/Components/Drv/Ina219Manager/Ina219Manager.hpp"

#include <Fw/Types/Assert.hpp>

namespace Drv {

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

Ina219Manager ::Ina219Manager(const char* const compName) : Ina219ManagerComponentBase(compName) {}

Ina219Manager ::~Ina219Manager() {}

// ----------------------------------------------------------------------
// Helper methods
// ----------------------------------------------------------------------

void Ina219Manager::configure(const struct device* dev) {
    this->m_dev = dev;
}

bool Ina219Manager::readChannel(enum sensor_channel chan, F64& value) {
    value = 0;
    if (!device_is_ready(this->m_dev)) {
        this->log_WARNING_HI_DeviceNotReady();
        return false;
    }
    this->log_WARNING_HI_DeviceNotReady_ThrottleClear();

    struct sensor_value reading;
    int status = sensor_sample_fetch_chan(this->m_dev, chan);
    if (status == 0) {
        status = sensor_channel_get(this->m_dev, chan, &reading);
    }
    if (status != 0) {
        this->log_WARNING_LO_ReadFailed(status);
        return false;
    }
    this->log_WARNING_LO_ReadFailed_ThrottleClear();
    value = sensor_value_to_double(&reading);
    return true;
}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

F64 Ina219Manager ::currentGet_handler(FwIndexType portNum) {
    F64 current;
    if (this->readChannel(SENSOR_CHAN_CURRENT, current)) {
        this->tlmWrite_Current(current);
    }
    return current;
}

F64 Ina219Manager ::powerGet_handler(FwIndexType portNum) {
    F64 power;
    if (this->readChannel(SENSOR_CHAN_POWER, power)) {
        this->tlmWrite_Power(power);
    }
    return power;
}

F64 Ina219Manager ::voltageGet_handler(FwIndexType portNum, Fw::Success& valid) {
    F64 voltage;
    valid = this->readChannel(SENSOR_CHAN_VOLTAGE, voltage) ? Fw::Success::SUCCESS : Fw::Success::FAILURE;
    if (valid == Fw::Success::SUCCESS) {
        this->tlmWrite_Voltage(voltage);
    }
    return voltage;
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void Ina219Manager::GetVoltage_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    F64 voltage;
    if (!this->readChannel(SENSOR_CHAN_VOLTAGE, voltage)) {
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    this->tlmWrite_Voltage(voltage);
    this->log_ACTIVITY_LO_VoltageReading(voltage);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Ina219Manager::GetCurrent_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    F64 current;
    if (!this->readChannel(SENSOR_CHAN_CURRENT, current)) {
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    this->tlmWrite_Current(current);
    this->log_ACTIVITY_LO_CurrentReading(current);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void Ina219Manager::GetPower_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    F64 power;
    if (!this->readChannel(SENSOR_CHAN_POWER, power)) {
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    this->tlmWrite_Power(power);
    this->log_ACTIVITY_LO_PowerReading(power);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

}  // namespace Drv
