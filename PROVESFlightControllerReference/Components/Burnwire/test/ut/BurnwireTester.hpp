// ======================================================================
// \title  BurnwireTester.hpp
// \brief  hpp file for Burnwire component test harness implementation class
// ======================================================================

#ifndef Components_BurnwireTester_HPP
#define Components_BurnwireTester_HPP

#include <atomic>
#include <thread>

#include "PROVESFlightControllerReference/Components/Burnwire/Burnwire.hpp"
#include "PROVESFlightControllerReference/Components/Burnwire/BurnwireGTestBase.hpp"

namespace Components {

class BurnwireTester final : public BurnwireGTestBase {
  public:
    static const FwSizeType MAX_HISTORY_SIZE = 100;
    static const FwEnumStoreType TEST_INSTANCE_ID = 0;

    BurnwireTester();
    ~BurnwireTester();

    //! A started burn drives both pins high on the first tick and low once SAFETY_TIMER ticks have passed
    void testSafetyTimerEndsBurn();

    //! The first 1 Hz tick after a start lands while STOP_BURNWIRE is between its pin writes (the rate group
    //! preempts the command thread on flight). Both pins must end low and stay low.
    void testTickDuringStopLeavesPinsLow();

  private:
    Drv::GpioStatus from_gpioSet_handler(FwIndexType portNum, const Fw::Logic& state) override;

    void connectPorts();
    void initComponents();

    Burnwire component;

    //! Last level written to each burnwire pin
    Fw::Logic m_level[2] = {Fw::Logic::LOW, Fw::Logic::LOW};

    //! Set to make the next LOW write start a rate-group tick on another thread
    std::atomic<bool> m_tickOnNextLow{false};
    std::atomic<bool> m_tickDone{false};
    std::thread m_tickThread;
};

}  // namespace Components

#endif
