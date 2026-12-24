// ======================================================================
// \title  LoadSwitchTester.hpp
// \brief  hpp file for LoadSwitch component test harness implementation class
// ======================================================================

#ifndef Components_LoadSwitchTester_HPP
#define Components_LoadSwitchTester_HPP

#include "PROVESFlightControllerReference/Components/LoadSwitch/LoadSwitch.hpp"
#include "PROVESFlightControllerReference/Components/LoadSwitch/LoadSwitchGTestBase.hpp"

namespace Components {

class LoadSwitchTester final : public LoadSwitchGTestBase {
  public:
    static const FwSizeType MAX_HISTORY_SIZE = 10;
    static const FwEnumStoreType TEST_INSTANCE_ID = 0;

    LoadSwitchTester();
    ~LoadSwitchTester();

    //! TURN_ON raises the pin, tells subscribers, reports the change and responds OK
    void testTurnOnDrivesPinAndNotifies();

    //! TURN_OFF on a switch the read shows is off changes nothing and responds OK
    void testTurnOffWhenAlreadyOffIsQuiet();

    //! A failed read must not make TURN_OFF a no-op: the pin is still driven LOW
    void testFailedReadStillDrivesTurnOff();

    //! A read that wrongly says OFF (driver reports OK) must not make TURN_OFF a no-op
    void testMisreadStillDrivesTurnOff();

    //! A failed write is reported and the command responds EXECUTION_ERROR
    void testFailedWriteFailsCommand();

    //! GET_IS_ON reports a failed read instead of a made-up state
    void testFailedReadFailsGetIsOn();

  private:
    //! Simulated GPIO: a read returns m_pin with m_readStatus, a write stores the level and returns m_writeStatus
    Drv::GpioStatus from_gpioGet_handler(FwIndexType portNum, Fw::Logic& state) override;
    Drv::GpioStatus from_gpioSet_handler(FwIndexType portNum, const Fw::Logic& state) override;

    void connectPorts();
    void initComponents();

    LoadSwitch component;
    Fw::Logic m_pin = Fw::Logic::LOW;
    bool m_misreadLow = false;
    Drv::GpioStatus m_readStatus = Drv::GpioStatus::OP_OK;
    Drv::GpioStatus m_writeStatus = Drv::GpioStatus::OP_OK;
};

}  // namespace Components

#endif
