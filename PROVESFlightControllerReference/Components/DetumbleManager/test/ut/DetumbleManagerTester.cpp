// ======================================================================
// \title  DetumbleManagerTester.cpp
// \brief  cpp file for DetumbleManager component test harness implementation class
// ======================================================================

#include "DetumbleManagerTester.hpp"

namespace Components {

namespace {
// Test epoch, away from zero so no timestamp equals Fw::ZERO_TIME
constexpr U32 EPOCH_SECONDS = 1000;
// Parameter defaults: 20 ms cooldown, 320 ms torque, deadband 5-8 deg/s, hysteresis above 720 deg/s
constexpr F64 BDOT_RATE_DEG_SEC = 100.0;
constexpr F64 HYSTERESIS_RATE_DEG_SEC = 800.0;
}  // namespace

// ----------------------------------------------------------------------
// Construction and destruction
// ----------------------------------------------------------------------

DetumbleManagerTester ::DetumbleManagerTester()
    : DetumbleManagerGTestBase("DetumbleManagerTester", DetumbleManagerTester::MAX_HISTORY_SIZE),
      component("DetumbleManager") {
    this->initComponents();
    this->connectPorts();
    this->component.loadParameters();
    this->clearHistory();
}

DetumbleManagerTester ::~DetumbleManagerTester() {}

// ----------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------

void DetumbleManagerTester ::testHysteresisPulseIsBounded() {
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->enableAndCoolDown(0);
    this->runAt(50);
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::SENSING_ANGULAR_VELOCITY);

    // X axis (the default): full drive on X+ and X-, zero on the rest, sent once
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_from_xPlusStart(0, 127);
    ASSERT_from_xMinusStart_SIZE(1);
    ASSERT_from_xMinusStart(0, -127);
    ASSERT_from_yPlusStart(0, 0);
    ASSERT_from_zMinusStart(0, 0);

    // Holding the pulse sends nothing more
    for (U32 ms = 70; ms <= 370; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_EQ(this->stopCalls(), 0u);

    // After TORQUE_DURATION only the driven coils are stopped, and the cycle returns to COOLDOWN
    this->runAt(390);
    ASSERT_from_xPlusStop_SIZE(1);
    ASSERT_from_xMinusStop_SIZE(1);
    ASSERT_EQ(this->stopCalls(), 2u);
    this->runAt(410);
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::COOLDOWN);
    ASSERT_EQ(this->stopCalls(), 2u);
}

void DetumbleManagerTester ::testDisableDuringPulseStopsCoils() {
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->enableAndCoolDown(0);
    this->runAt(50);
    ASSERT_from_xPlusStart_SIZE(1);

    this->sendCmd_SET_MODE(0, 1, DetumbleMode::DISABLED);
    this->runAt(70);
    ASSERT_from_xPlusStop_SIZE(1);
    ASSERT_from_xMinusStop_SIZE(1);
    ASSERT_EQ(this->stopCalls(), 2u);

    // Coils are off: staying disabled sends nothing more
    for (U32 ms = 90; ms <= 1000; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_EQ(this->stopCalls(), 2u);
    ASSERT_from_xPlusStart_SIZE(1);
}

void DetumbleManagerTester ::testSafeModeDuringPulseStopsCoils() {
    this->m_rate_deg_sec = BDOT_RATE_DEG_SEC;
    this->m_field_slope_gauss_sec = 1.0;
    this->enableAndCoolDown(0);
    for (U32 ms = 50; ms <= 150; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_NE(this->fromPortHistory_xPlusStart->at(0).val, 0);

    this->invoke_to_systemModeChanged(0, Components::SystemMode::SAFE_MODE);
    this->runAt(170);
    ASSERT_from_xPlusStop_SIZE(1);
    ASSERT_from_xMinusStop_SIZE(1);
}

void DetumbleManagerTester ::testFailedStopIsRetried() {
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->m_stop_failures[MagnetorquerCoil::X_PLUS] = 2;
    this->enableAndCoolDown(0);
    this->runAt(50);

    this->sendCmd_SET_MODE(0, 1, DetumbleMode::DISABLED);
    this->runAt(70);
    ASSERT_from_xPlusStop_SIZE(1);
    ASSERT_EVENTS_MagnetorquerStopFailed_SIZE(1);
    ASSERT_EVENTS_MagnetorquerStopFailed(0, MagnetorquerCoil::X_PLUS);

    // Only the coil that failed is retried, until its stop succeeds
    this->runAt(90);
    this->runAt(110);
    this->runAt(130);
    ASSERT_from_xPlusStop_SIZE(3);
    ASSERT_from_xMinusStop_SIZE(1);
}

void DetumbleManagerTester ::testStopFailureReportedOncePerCoil() {
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->m_stop_failures[MagnetorquerCoil::X_PLUS] = 4;
    this->m_stop_failures[MagnetorquerCoil::X_MINUS] = 1;
    this->enableAndCoolDown(0);
    this->runAt(50);
    this->sendCmd_SET_MODE(0, 1, DetumbleMode::DISABLED);
    for (U32 ms = 70; ms <= 170; ms += 20) {
        this->runAt(ms);
    }
    // X+ failed 4 times and X- once, but each is reported once; a stuck X+ does not hide X-
    ASSERT_from_xPlusStop_SIZE(5);
    ASSERT_from_xMinusStop_SIZE(2);
    ASSERT_EVENTS_MagnetorquerStopFailed_SIZE(2);
    ASSERT_EVENTS_MagnetorquerStopFailed(0, MagnetorquerCoil::X_PLUS);
    ASSERT_EVENTS_MagnetorquerStopFailed(1, MagnetorquerCoil::X_MINUS);

    // After a success, a new failure on the next pulse is reported again
    this->m_stop_failures[MagnetorquerCoil::X_PLUS] = 1;
    this->enableAndCoolDown(1000);
    this->runAt(1050);
    this->sendCmd_SET_MODE(0, 1, DetumbleMode::DISABLED);
    this->runAt(1070);
    ASSERT_EVENTS_MagnetorquerStopFailed_SIZE(3);
    ASSERT_EVENTS_MagnetorquerStopFailed(2, MagnetorquerCoil::X_PLUS);
}

void DetumbleManagerTester ::testCooldownWaitsForCoilsOff() {
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->m_stop_failures[MagnetorquerCoil::X_PLUS] = 3;
    this->enableAndCoolDown(0);
    this->runAt(50);   // pulse starts
    this->runAt(390);  // pulse ends, X+ stop fails (1)
    this->runAt(410);  // COOLDOWN, retry fails (2); settling timer must not start yet
    this->runAt(430);  // retry fails (3)
    this->runAt(450);  // retry succeeds; coils are off, settling timer starts now
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::COOLDOWN);
    this->runAt(470);  // 20 ms elapsed (== COOLDOWN_DURATION, not >): still settling in COOLDOWN
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::COOLDOWN);
    this->runAt(490);  // 40 ms > COOLDOWN_DURATION: exits COOLDOWN to SENSING_ANGULAR_VELOCITY
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::COOLDOWN);
    this->runAt(510);  // SENSING_ANGULAR_VELOCITY starts the next pulse
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::SENSING_ANGULAR_VELOCITY);
    ASSERT_from_xPlusStop_SIZE(4);
    ASSERT_from_xPlusStart_SIZE(2);
}

void DetumbleManagerTester ::testCooldownSettlingStartsAfterCoilsOff() {
    this->paramSet_COOLDOWN_DURATION(Fw::TimeIntervalValue(0, 100000), Fw::ParamValid::VALID);
    this->paramSend_COOLDOWN_DURATION(0, 0);
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->m_stop_failures[MagnetorquerCoil::X_PLUS] = 6;  // 120 ms of stop retries (> 100 ms COOLDOWN_DURATION)

    this->sendCmd_SET_MODE(0, 0, DetumbleMode::AUTO);
    this->runAt(0);
    this->runAt(120);  // initial cooldown ends (> 100 ms)
    this->runAt(140);  // pulse starts
    ASSERT_from_xPlusStart_SIZE(1);

    // Pulse ends at 480 ms (> 320 ms), X+ stop fails at 480, 500, 520, 540, 560, 580 ms, succeeds at 600 ms
    this->runAt(480);
    for (U32 ms = 500; ms <= 600; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStop_SIZE(7);
    ASSERT_from_xPlusStart_SIZE(1);

    // Full 100 ms settling must elapse after 600 ms: at 700 ms (100 ms elapsed) still COOLDOWN
    for (U32 ms = 620; ms <= 700; ms += 20) {
        this->runAt(ms);
        ASSERT_from_xPlusStart_SIZE(1);
        ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::COOLDOWN);
    }
    this->runAt(720);  // 120 ms > 100 ms: exits COOLDOWN
    ASSERT_from_xPlusStart_SIZE(1);
    this->runAt(740);  // SENSING_ANGULAR_VELOCITY starts the next pulse
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::SENSING_ANGULAR_VELOCITY);
    ASSERT_from_xPlusStart_SIZE(2);
}

void DetumbleManagerTester ::testFailedStartIsReportedAndStopped() {
    // Y+ gets drive level 0 in an X-axis pulse, so only a failed start makes it need a stop
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->m_start_failures[MagnetorquerCoil::Y_PLUS] = 1;
    this->enableAndCoolDown(0);
    this->runAt(50);
    ASSERT_EVENTS_MagnetorquerStartFailed_SIZE(1);
    ASSERT_EVENTS_MagnetorquerStartFailed(0, MagnetorquerCoil::Y_PLUS);
    this->runAt(390);
    ASSERT_from_yPlusStop_SIZE(1);
    ASSERT_from_yMinusStop_SIZE(0);
}

void DetumbleManagerTester ::testMissedReadRestartsSampleSet() {
    this->m_rate_deg_sec = BDOT_RATE_DEG_SEC;
    this->m_field_slope_gauss_sec = 1.0;
    this->enableAndCoolDown(0);
    this->runAt(50);  // BDOT chosen
    this->runAt(70);
    this->runAt(90);
    this->m_field_read_failures = 1;
    this->runAt(110);  // read fails: the two samples are dropped
    ASSERT_EVENTS_MagneticFieldRetrievalFailed_SIZE(1);
    for (U32 ms = 130; ms <= 190; ms += 20) {
        this->runAt(ms);
    }
    // Only four fresh samples so far (130..190 ms); without emptySampleSet(), the fifth would have fired at 170 ms
    ASSERT_from_xPlusStart_SIZE(0);
    this->runAt(210);  // fifth fresh sample completes the evenly spaced set
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_TLM_TimeBetweenMagneticFieldReadings_SIZE(1);
    ASSERT_TLM_TimeBetweenMagneticFieldReadings(0, Fw::TimeIntervalValue(0, 20000));
}

void DetumbleManagerTester ::testReEnableStartsWithFreshSamples() {
    // Two samples of a 0 G field, then disable
    this->m_rate_deg_sec = BDOT_RATE_DEG_SEC;
    this->enableAndCoolDown(0);
    this->runAt(50);
    this->runAt(70);
    this->runAt(90);
    this->sendCmd_SET_MODE(0, 1, DetumbleMode::DISABLED);
    this->runAt(110);

    // An hour later the field is a steady 0.5 G. A fresh set sees no change, so every coil gets 0.
    // Mixing in the old 0 G samples would read as a large dB/dt and drive the coils.
    this->m_field_x_gauss = 0.5;
    const U32 later_ms = 3600000;
    this->enableAndCoolDown(later_ms);
    for (U32 ms = later_ms + 50; ms <= later_ms + 150; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_from_xPlusStart(0, 0);
    ASSERT_from_xMinusStart(0, 0);
}

void DetumbleManagerTester ::testBDotUsesTickSpacing() {
    this->m_rate_deg_sec = BDOT_RATE_DEG_SEC;
    this->m_field_slope_gauss_sec = 1.0;
    this->enableAndCoolDown(0);
    for (U32 ms = 50; ms <= 150; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStart_SIZE(1);
    // Samples at 70..150 ms are 20 ms apart, though the magnetometer outputs every 10 ms
    ASSERT_TLM_TimeBetweenMagneticFieldReadings_SIZE(1);
    ASSERT_TLM_TimeBetweenMagneticFieldReadings(0, Fw::TimeIntervalValue(0, 20000));
}

void DetumbleManagerTester ::testOverlongUsecondsCarryIntoSeconds() {
    // {0, 1500000} is 1.5 s; Fw::TimeInterval asserts on useconds >= 1000000, so the component must carry it
    this->paramSet_COOLDOWN_DURATION(Fw::TimeIntervalValue(0, 1500000), Fw::ParamValid::VALID);
    this->paramSend_COOLDOWN_DURATION(0, 0);
    this->paramSet_TORQUE_DURATION(Fw::TimeIntervalValue(0, 1500000), Fw::ParamValid::VALID);
    this->paramSend_TORQUE_DURATION(0, 0);
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->sendCmd_SET_MODE(0, 0, DetumbleMode::AUTO);

    this->runAt(0);
    this->runAt(1500);
    ASSERT_TLM_State(this->tlmHistory_State->size() - 1, DetumbleState::COOLDOWN);
    this->runAt(1520);  // cooldown over
    this->runAt(1540);  // pulse starts
    ASSERT_from_xPlusStart_SIZE(1);
    this->runAt(3040);
    ASSERT_EQ(this->stopCalls(), 0u);
    this->runAt(3060);
    ASSERT_from_xPlusStop_SIZE(1);
    ASSERT_TLM_TorqueDuration_SIZE(1);
    ASSERT_TLM_TorqueDuration(0, Fw::TimeIntervalValue(1, 520000));
}

void DetumbleManagerTester ::testDeadbandParamSetAnnouncesOnlyItself() {
    this->paramSet_DEADBAND_UPPER_THRESHOLD(9.0, Fw::ParamValid::VALID);
    this->paramSend_DEADBAND_UPPER_THRESHOLD(0, 0);
    ASSERT_EVENTS_DeadbandUpperThresholdParamSet_SIZE(1);
    ASSERT_EVENTS_DeadbandLowerThresholdParamSet_SIZE(0);
    ASSERT_EVENTS_GainParamSet_SIZE(0);
    ASSERT_EVENTS_SIZE(1);

    this->clearHistory();
    this->paramSet_DEADBAND_LOWER_THRESHOLD(4.0, Fw::ParamValid::VALID);
    this->paramSend_DEADBAND_LOWER_THRESHOLD(0, 0);
    ASSERT_EVENTS_DeadbandLowerThresholdParamSet_SIZE(1);
    ASSERT_EVENTS_GainParamSet_SIZE(0);
    ASSERT_EVENTS_SIZE(1);
}

void DetumbleManagerTester ::testCoilParameterAppliesWithoutReboot() {
    this->m_rate_deg_sec = BDOT_RATE_DEG_SEC;
    this->m_field_slope_gauss_sec = 1.0;
    this->enableAndCoolDown(0);
    for (U32 ms = 50; ms <= 150; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStart_SIZE(1);
    ASSERT_NE(this->fromPortHistory_xPlusStart->at(0).val, 0);

    // 0 V on X+ means no current: the next pulse gives X+ drive level 0 while X- still drives
    this->paramSet_X_PLUS_VOLTAGE(0.0, Fw::ParamValid::VALID);
    this->paramSend_X_PLUS_VOLTAGE(0, 0);
    for (U32 ms = 170; ms <= 1000 && this->fromPortHistory_xPlusStart->size() < 2; ms += 20) {
        this->runAt(ms);
    }
    ASSERT_from_xPlusStart_SIZE(2);
    ASSERT_from_xPlusStart(1, 0);
    ASSERT_NE(this->fromPortHistory_xMinusStart->at(1).val, 0);
}

void DetumbleManagerTester ::testStrategyIsTelemetered() {
    this->m_rate_deg_sec = HYSTERESIS_RATE_DEG_SEC;
    this->enableAndCoolDown(0);
    this->runAt(50);
    ASSERT_TLM_DetumbleStrategy_SIZE(1);
    ASSERT_TLM_DetumbleStrategy(0, DetumbleStrategy::HYSTERESIS);

    // Disabling shows IDLE rather than the last strategy
    this->sendCmd_SET_MODE(0, 1, DetumbleMode::DISABLED);
    this->runAt(70);
    ASSERT_TLM_DetumbleStrategy(this->tlmHistory_DetumbleStrategy->size() - 1, DetumbleStrategy::IDLE);
}

// ----------------------------------------------------------------------
// Handler overrides for typed from ports
// ----------------------------------------------------------------------

F64 DetumbleManagerTester ::from_angularVelocityMagnitudeGet_handler(FwIndexType portNum,
                                                                     Fw::Success& condition,
                                                                     const Components::AngularUnit& unit) {
    condition = Fw::Success::SUCCESS;
    return this->m_rate_deg_sec;
}

Components::SystemMode DetumbleManagerTester ::from_getSystemMode_handler(FwIndexType portNum) {
    return Components::SystemMode::NORMAL;
}

Drv::MagneticField DetumbleManagerTester ::from_magneticFieldGet_handler(FwIndexType portNum, Fw::Success& condition) {
    if (this->m_field_read_failures > 0) {
        this->m_field_read_failures--;
        condition = Fw::Success::FAILURE;
        return Drv::MagneticField();
    }
    condition = Fw::Success::SUCCESS;
    const F64 x = this->m_field_x_gauss + this->m_field_slope_gauss_sec * static_cast<F64>(this->m_now_ms) / 1000.0;
    const Fw::Time now(EPOCH_SECONDS + this->m_now_ms / 1000, (this->m_now_ms % 1000) * 1000);
    return Drv::MagneticField(x, 0.0, 0.0,
                              Fw::TimeValue(now.getTimeBase(), now.getContext(), now.getSeconds(), now.getUSeconds()));
}

Fw::TimeIntervalValue DetumbleManagerTester ::from_magneticFieldSamplingPeriodGet_handler(FwIndexType portNum,
                                                                                          Fw::Success& condition) {
    // LIS2MDL default output rate, 100 Hz
    condition = Fw::Success::SUCCESS;
    return Fw::TimeIntervalValue(0, 10000);
}

Fw::Success DetumbleManagerTester ::from_xPlusStart_handler(FwIndexType portNum, I8 val) {
    this->pushFromPortEntry_xPlusStart(val);
    return this->driverResult(this->m_start_failures, MagnetorquerCoil::X_PLUS);
}

Fw::Success DetumbleManagerTester ::from_xPlusStop_handler(FwIndexType portNum) {
    this->pushFromPortEntry_xPlusStop();
    return this->driverResult(this->m_stop_failures, MagnetorquerCoil::X_PLUS);
}

Fw::Success DetumbleManagerTester ::from_xMinusStart_handler(FwIndexType portNum, I8 val) {
    this->pushFromPortEntry_xMinusStart(val);
    return this->driverResult(this->m_start_failures, MagnetorquerCoil::X_MINUS);
}

Fw::Success DetumbleManagerTester ::from_xMinusStop_handler(FwIndexType portNum) {
    this->pushFromPortEntry_xMinusStop();
    return this->driverResult(this->m_stop_failures, MagnetorquerCoil::X_MINUS);
}

Fw::Success DetumbleManagerTester ::from_yPlusStart_handler(FwIndexType portNum, I8 val) {
    this->pushFromPortEntry_yPlusStart(val);
    return this->driverResult(this->m_start_failures, MagnetorquerCoil::Y_PLUS);
}

Fw::Success DetumbleManagerTester ::from_yPlusStop_handler(FwIndexType portNum) {
    this->pushFromPortEntry_yPlusStop();
    return this->driverResult(this->m_stop_failures, MagnetorquerCoil::Y_PLUS);
}

Fw::Success DetumbleManagerTester ::from_yMinusStart_handler(FwIndexType portNum, I8 val) {
    this->pushFromPortEntry_yMinusStart(val);
    return this->driverResult(this->m_start_failures, MagnetorquerCoil::Y_MINUS);
}

Fw::Success DetumbleManagerTester ::from_yMinusStop_handler(FwIndexType portNum) {
    this->pushFromPortEntry_yMinusStop();
    return this->driverResult(this->m_stop_failures, MagnetorquerCoil::Y_MINUS);
}

Fw::Success DetumbleManagerTester ::from_zMinusStart_handler(FwIndexType portNum, I8 val) {
    this->pushFromPortEntry_zMinusStart(val);
    return this->driverResult(this->m_start_failures, MagnetorquerCoil::Z_MINUS);
}

Fw::Success DetumbleManagerTester ::from_zMinusStop_handler(FwIndexType portNum) {
    this->pushFromPortEntry_zMinusStop();
    return this->driverResult(this->m_stop_failures, MagnetorquerCoil::Z_MINUS);
}

// ----------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------

void DetumbleManagerTester ::runAt(U32 ms) {
    this->m_now_ms = ms;
    this->setTestTime(Fw::Time(EPOCH_SECONDS + ms / 1000, (ms % 1000) * 1000));
    this->invoke_to_run(0, 0);
}

void DetumbleManagerTester ::enableAndCoolDown(U32 start_ms) {
    this->sendCmd_SET_MODE(0, 0, DetumbleMode::AUTO);
    this->runAt(start_ms);       // COOLDOWN starts
    this->runAt(start_ms + 30);  // 30 ms > COOLDOWN_DURATION: on to SENSING_ANGULAR_VELOCITY
}

FwSizeType DetumbleManagerTester ::stopCalls() const {
    return this->fromPortHistorySize_xPlusStop + this->fromPortHistorySize_xMinusStop +
           this->fromPortHistorySize_yPlusStop + this->fromPortHistorySize_yMinusStop +
           this->fromPortHistorySize_zMinusStop;
}

Fw::Success DetumbleManagerTester ::driverResult(std::array<U32, MagnetorquerCoil::NUM_CONSTANTS>& failures,
                                                 MagnetorquerCoil::T coil) {
    if (failures[coil] > 0) {
        failures[coil]--;
        return Fw::Success::FAILURE;
    }
    return Fw::Success::SUCCESS;
}

}  // namespace Components
