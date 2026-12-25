// ======================================================================
// \title  DetumbleManagerTester.hpp
// \brief  hpp file for DetumbleManager component test harness implementation class
// ======================================================================

#ifndef Components_DetumbleManagerTester_HPP
#define Components_DetumbleManagerTester_HPP

#include "PROVESFlightControllerReference/Components/DetumbleManager/DetumbleManager.hpp"
#include "PROVESFlightControllerReference/Components/DetumbleManager/DetumbleManagerGTestBase.hpp"

namespace Components {

class DetumbleManagerTester final : public DetumbleManagerGTestBase {
  public:
    static const FwSizeType MAX_HISTORY_SIZE = 100;
    static const FwEnumStoreType TEST_INSTANCE_ID = 0;

    DetumbleManagerTester();
    ~DetumbleManagerTester();

  public:
    // ----------------------------------------------------------------------
    // Tests
    // ----------------------------------------------------------------------

    //! A hysteresis pulse sends its drive levels once and stops the coils after TORQUE_DURATION
    void testHysteresisPulseIsBounded();

    //! DISABLED during a hysteresis pulse stops the driven coils, once
    void testDisableDuringPulseStopsCoils();

    //! SAFE_MODE during a B-dot pulse stops the driven coils
    void testSafeModeDuringPulseStopsCoils();

    //! A stop that fails is reported and retried on the next run until it succeeds
    void testFailedStopIsRetried();

    //! Each coil's failing stop is reported once, then again only after it has succeeded
    void testStopFailureReportedOncePerCoil();

    //! COOLDOWN does not end, and no new pulse starts, while a coil may still be driving
    void testCooldownWaitsForCoilsOff();

    //! COOLDOWN settling timer starts only after the last energized coil stops, even when stop retries exceed
    //! COOLDOWN_DURATION
    void testCooldownSettlingStartsAfterCoilsOff();

    //! A coil whose start fails is reported and stopped at the end of the pulse
    void testFailedStartIsReportedAndStopped();

    //! A failed magnetometer read restarts the sample set, so the stencil sees even spacing
    void testMissedReadRestartsSampleSet();

    //! Samples from before a disable are not used after the next enable
    void testReEnableStartsWithFreshSamples();

    //! B-dot uses the time the samples really span: one read per 20 ms tick, not the 10 ms output period
    void testBDotUsesTickSpacing();

    //! A duration whose useconds is 1 s or more is read as the longer interval, without an assert
    void testOverlongUsecondsCarryIntoSeconds();

    //! Setting a deadband threshold announces that parameter alone
    void testDeadbandParamSetAnnouncesOnlyItself();

    //! A coil parameter set after boot is used by the next B-dot pulse
    void testCoilParameterAppliesWithoutReboot();

    //! The strategy picked each cycle is telemetered, and IDLE once disabled
    void testStrategyIsTelemetered();

  private:
    // ----------------------------------------------------------------------
    // Handler overrides for typed from ports
    // ----------------------------------------------------------------------

    F64 from_angularVelocityMagnitudeGet_handler(FwIndexType portNum,
                                                 Fw::Success& condition,
                                                 const Components::AngularUnit& unit) override;
    Components::SystemMode from_getSystemMode_handler(FwIndexType portNum) override;
    Drv::MagneticField from_magneticFieldGet_handler(FwIndexType portNum, Fw::Success& condition) override;
    Fw::TimeIntervalValue from_magneticFieldSamplingPeriodGet_handler(FwIndexType portNum,
                                                                      Fw::Success& condition) override;
    // The coil drivers accept every command except the failures queued in m_start_failures and m_stop_failures
    Fw::Success from_xPlusStart_handler(FwIndexType portNum, I8 val) override;
    Fw::Success from_xMinusStart_handler(FwIndexType portNum, I8 val) override;
    Fw::Success from_yPlusStart_handler(FwIndexType portNum, I8 val) override;
    Fw::Success from_yMinusStart_handler(FwIndexType portNum, I8 val) override;
    Fw::Success from_zMinusStart_handler(FwIndexType portNum, I8 val) override;
    Fw::Success from_xPlusStop_handler(FwIndexType portNum) override;
    Fw::Success from_xMinusStop_handler(FwIndexType portNum) override;
    Fw::Success from_yPlusStop_handler(FwIndexType portNum) override;
    Fw::Success from_yMinusStop_handler(FwIndexType portNum) override;
    Fw::Success from_zMinusStop_handler(FwIndexType portNum) override;

  private:
    // ----------------------------------------------------------------------
    // Helpers
    // ----------------------------------------------------------------------

    void connectPorts();
    void initComponents();

    //! Set the time to ms after the test epoch and run one rate group cycle
    void runAt(U32 ms);

    //! Enable AUTO and run from COOLDOWN into SENSING_ANGULAR_VELOCITY, ending at start_ms + 30
    void enableAndCoolDown(U32 start_ms);

    //! Total stop calls across all five coils
    FwSizeType stopCalls() const;

    //! Use up one queued failure for the coil, if any
    Fw::Success driverResult(std::array<U32, MagnetorquerCoil::NUM_CONSTANTS>& failures, MagnetorquerCoil::T coil);

  private:
    DetumbleManager component;

    F64 m_rate_deg_sec = 0.0;           //!< Angular rate the IMU reports
    F64 m_field_x_gauss = 0.0;          //!< X field the magnetometer reports, plus m_field_slope per second
    F64 m_field_slope_gauss_sec = 0.0;  //!< X field rate of change
    U32 m_now_ms = 0;                   //!< Current test time after the epoch
    std::array<U32, MagnetorquerCoil::NUM_CONSTANTS> m_start_failures{};  //!< Upcoming start failures per coil
    std::array<U32, MagnetorquerCoil::NUM_CONSTANTS> m_stop_failures{};   //!< Upcoming stop failures per coil
    U32 m_field_read_failures = 0;                                        //!< Upcoming magnetometer read failures
};

}  // namespace Components

#endif
