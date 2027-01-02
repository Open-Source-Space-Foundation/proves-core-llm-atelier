// ======================================================================
// \title  ModeManagerTester.cpp
// \author ncc-michael
// \brief  cpp file for ModeManager component test harness implementation class
// ======================================================================

#include "ModeManagerTester.hpp"

#include <limits>

#include "Fw/Time/TimeIntervalValueSerializableAc.hpp"
#include "Os/File.hpp"
#include "Os/FileSystem.hpp"

namespace Components {

// Default value of the SAFEMODE_SEQUENCE_FILE parameter (see ModeManager.fpp)
static const char* const SAFE_MODE_SEQUENCE_FILE = "/seq/enter_safe.bin";

// ----------------------------------------------------------------------
// Construction and destruction
// ----------------------------------------------------------------------

ModeManagerTester ::ModeManagerTester(bool deferBoot)
    : ModeManagerGTestBase("ModeManagerTester", ModeManagerTester::MAX_HISTORY_SIZE), component("ModeManager") {
    this->initComponents();
    this->connectPorts();
    // Hermetic persistence: UT builds put the state file in the current
    // working directory (see ModeManager::STATE_FILE_PATH); start every test
    // from a clean slate
    (void)Os::FileSystem::removeFile(TEST_STATE_FILE);
    if (!deferBoot) {
        // Parameter valid flags start UNINIT; both commandLossCheck() and
        // runSafeModeSequence() FW_ASSERT on them, so parameters must be loaded
        // (picking up the FPP defaults) before the first handler runs
        this->component.loadParameters();
    }
    // deferBoot=true: the persistence tests seed the state file first and then
    // call bootFromPersistentState(), which mirrors the topology boot ordering
}

ModeManagerTester ::~ModeManagerTester() {
    (void)Os::FileSystem::removeFile(TEST_STATE_FILE);
    this->component.deinit();
}

// ----------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------

void ModeManagerTester ::testInitialState() {
    // With no persisted state file the component boots in NORMAL mode
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // The query commands succeed and report NORMAL / NONE via events
    this->sendCmd_GET_CURRENT_MODE(0, 1);
    this->sendCmd_GET_SAFE_MODE_REASON(0, 2);
    ASSERT_CMD_RESPONSE_SIZE(2);
    ASSERT_CMD_RESPONSE(0, ModeManagerComponentBase::OPCODE_GET_CURRENT_MODE, 1, Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_CMD_RESPONSE(1, ModeManagerComponentBase::OPCODE_GET_SAFE_MODE_REASON, 2,
                        Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EVENTS_CurrentModeReading_SIZE(1);
    ASSERT_EVENTS_CurrentModeReading(0, Components::SystemMode::NORMAL);
    ASSERT_EVENTS_CurrentSafeModeReasonReading_SIZE(1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::NONE);

    // A nominal 1Hz tick with healthy voltage is quiet: telemetry only
    this->clearHistory();
    this->tick(1);
    ASSERT_from_voltageGet_SIZE(1);
    ASSERT_TLM_CurrentMode_SIZE(1);
    ASSERT_TLM_CurrentMode(0, 2);
    ASSERT_TLM_CurrentSafeModeReason_SIZE(1);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::NONE);
    ASSERT_TLM_SafeModeEntryCount_SIZE(1);
    ASSERT_TLM_SafeModeEntryCount(0, 0);
    ASSERT_EVENTS_SIZE(0);
    ASSERT_from_runSequence_SIZE(0);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_stopWatchdog_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);
}

void ModeManagerTester ::testForceSafeModeCommand() {
    const U32 cmdSeq = 10;
    this->sendCmd_FORCE_SAFE_MODE(0, cmdSeq);

    // Command succeeds and reports manual entry with reason "Ground command"
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, ModeManagerComponentBase::OPCODE_FORCE_SAFE_MODE, cmdSeq,
                        Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EVENTS_SIZE(2);
    ASSERT_EVENTS_ManualSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "Ground command");
    // The state save to the (now writable) file succeeds silently
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(0);

    // The safe mode sequence is dispatched with the default sequence file
    ASSERT_from_runSequence_SIZE(1);
    ASSERT_from_runSequence(0, Fw::String(SAFE_MODE_SEQUENCE_FILE), Svc::SeqArgs());

    // All 8 load switches are commanded off and the mode change is broadcast
    // Note: only the _SIZE assertion exists for argument-less signal ports
    ASSERT_from_loadSwitchTurnOff_SIZE(8);
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_modeChanged_SIZE(1);
    ASSERT_from_modeChanged(0, Components::SystemMode::SAFE_MODE);

    // Telemetry reflects the transition immediately (no rate group tick needed)
    ASSERT_TLM_CurrentMode(0, 1);
    ASSERT_TLM_SafeModeEntryCount(0, 1);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::GROUND_COMMAND);

    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testForceSafeModeIdempotent() {
    this->sendCmd_FORCE_SAFE_MODE(0, 1);
    this->clearHistory();

    // A second FORCE_SAFE_MODE while in safe mode is an OK no-op:
    // no events, no sequence, no switch activity, no mode broadcast
    this->sendCmd_FORCE_SAFE_MODE(0, 2);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, ModeManagerComponentBase::OPCODE_FORCE_SAFE_MODE, 2, Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_from_runSequence_SIZE(0);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);
    ASSERT_TLM_SafeModeEntryCount_SIZE(0);

    // The entry count is still 1: the next tick telemeters the same value
    this->tick(1);
    ASSERT_TLM_SafeModeEntryCount_SIZE(1);
    ASSERT_TLM_SafeModeEntryCount(0, 1);
}

void ModeManagerTester ::testExitSafeModeCommand() {
    this->sendCmd_FORCE_SAFE_MODE(0, 1);
    this->clearHistory();

    const U32 cmdSeq = 11;
    this->sendCmd_EXIT_SAFE_MODE(0, cmdSeq);

    // Command succeeds and reports the exit
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, ModeManagerComponentBase::OPCODE_EXIT_SAFE_MODE, cmdSeq,
                        Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_ExitingSafeMode_SIZE(1);

    // The 6 face switches are commanded back on and NORMAL is broadcast
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_modeChanged_SIZE(1);
    ASSERT_from_modeChanged(0, Components::SystemMode::NORMAL);

    // Mode and reason are updated; the entry count channel is NOT re-written on exit
    ASSERT_TLM_CurrentMode(0, 2);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::NONE);
    ASSERT_TLM_SafeModeEntryCount_SIZE(0);

    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // The reason really is cleared, not just telemetered as NONE
    this->clearHistory();
    this->sendCmd_GET_SAFE_MODE_REASON(0, 12);
    ASSERT_EVENTS_CurrentSafeModeReasonReading_SIZE(1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::NONE);
}

void ModeManagerTester ::testExitSafeModeWhenAlreadyNormal() {
    // EXIT_SAFE_MODE in NORMAL mode is an OK no-op (older startup sequences send it on every boot):
    // no event, no switch activity, no mode broadcast
    this->clearHistory();
    this->sendCmd_EXIT_SAFE_MODE(0, 5);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, ModeManagerComponentBase::OPCODE_EXIT_SAFE_MODE, 5, Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EVENTS_SIZE(0);
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
}

void ModeManagerTester ::testModeQueryCommandsInSafeMode() {
    this->sendCmd_FORCE_SAFE_MODE(0, 1);
    this->clearHistory();

    this->sendCmd_GET_CURRENT_MODE(0, 2);
    this->sendCmd_GET_SAFE_MODE_REASON(0, 3);
    ASSERT_CMD_RESPONSE_SIZE(2);
    ASSERT_CMD_RESPONSE(0, ModeManagerComponentBase::OPCODE_GET_CURRENT_MODE, 2, Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_CMD_RESPONSE(1, ModeManagerComponentBase::OPCODE_GET_SAFE_MODE_REASON, 3,
                        Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_EVENTS_CurrentModeReading_SIZE(1);
    ASSERT_EVENTS_CurrentModeReading(0, Components::SystemMode::SAFE_MODE);
    ASSERT_EVENTS_CurrentSafeModeReasonReading_SIZE(1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::GROUND_COMMAND);
}

void ModeManagerTester ::testForceSafeModePortDefaultsReason() {
    this->invoke_to_forceSafeMode(0, Components::SafeModeReason::NONE);

    // A NONE reason is promoted to EXTERNAL_REQUEST
    ASSERT_EVENTS_SIZE(2);
    ASSERT_EVENTS_ExternalFaultDetected_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "External component request");
    ASSERT_from_runSequence_SIZE(1);
    ASSERT_from_runSequence(0, Fw::String(SAFE_MODE_SEQUENCE_FILE), Svc::SeqArgs());
    ASSERT_from_loadSwitchTurnOff_SIZE(8);
    ASSERT_from_modeChanged_SIZE(1);
    ASSERT_from_modeChanged(0, Components::SystemMode::SAFE_MODE);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::EXTERNAL_REQUEST);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testForceSafeModePortExplicitReason() {
    // An explicit reason (LORA) is passed through unchanged
    this->invoke_to_forceSafeMode(0, Components::SafeModeReason::LORA);

    ASSERT_EVENTS_SIZE(2);
    ASSERT_EVENTS_ExternalFaultDetected_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "LoRa communication fault");
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::LORA);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testForceSafeModePortIgnoredInSafeMode() {
    this->sendCmd_FORCE_SAFE_MODE(0, 1);
    this->clearHistory();

    // A port request while already in safe mode is ignored with a warning
    this->invoke_to_forceSafeMode(0, Components::SafeModeReason::LORA);

    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_SafeModeRequestIgnored_SIZE(1);
    ASSERT_from_runSequence_SIZE(0);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);

    // The original reason (GROUND_COMMAND) is preserved, not overwritten
    this->clearHistory();
    this->sendCmd_GET_SAFE_MODE_REASON(0, 2);
    ASSERT_EVENTS_CurrentSafeModeReasonReading_SIZE(1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::GROUND_COMMAND);
}

void ModeManagerTester ::testVoltageEntryThresholdBoundary() {
    // Debounce of 1 second isolates the threshold comparison itself.
    // This is the scenario the HWIL suite permanently skips (test_safe_05):
    // it cannot manipulate the battery, but the UT injects any voltage.
    this->setDebounceSeconds(1);

    // Exactly at the 6.7 V threshold: comparison is strictly below, no entry
    this->m_voltage = 6.7;
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // Just above threshold: no entry
    this->m_voltage = 6.75;
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);

    // Just below threshold: automatic entry with reason LOW_BATTERY
    this->clearHistory();
    this->m_voltage = 6.6875;  // exactly representable as F32
    this->tick(1);
    ASSERT_EVENTS_SIZE(2);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::LOW_BATTERY, 6.6875f);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "Low battery voltage");
    ASSERT_from_runSequence_SIZE(1);
    ASSERT_from_runSequence(0, Fw::String(SAFE_MODE_SEQUENCE_FILE), Svc::SeqArgs());
    ASSERT_from_loadSwitchTurnOff_SIZE(8);
    ASSERT_from_modeChanged_SIZE(1);
    ASSERT_from_modeChanged(0, Components::SystemMode::SAFE_MODE);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // The entering tick writes the reason twice: once inside enterSafeMode
    // and once at the end of the run handler
    ASSERT_TLM_CurrentSafeModeReason_SIZE(2);
    ASSERT_TLM_CurrentSafeModeReason(1, Components::SafeModeReason::LOW_BATTERY);
}

void ModeManagerTester ::testVoltageEntryDebounceDefaultTenSeconds() {
    // Healthy ticks beforehand must not count toward the debounce
    this->tick(3);

    // 9 consecutive low-voltage seconds: still NORMAL (default debounce is 10)
    this->m_voltage = 6.5;
    this->tick(9);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // The 10th consecutive low second triggers automatic entry
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::LOW_BATTERY, 6.5f);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testVoltageDebounceResetOnRecovery() {
    // 9 low seconds, then one healthy second: the debounce counter resets
    this->m_voltage = 6.5;
    this->tick(9);
    this->m_voltage = 8.5;
    this->tick(1);

    // 9 more low seconds: still NORMAL because the count restarted
    this->m_voltage = 6.5;
    this->tick(9);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // The 10th consecutive low second finally triggers entry
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testVoltageRecoveryThresholdBoundary() {
    // The scenario the HWIL suite permanently skips (test_safe_06)
    this->setDebounceSeconds(1);

    // Enter safe mode with reason LOW_BATTERY
    this->m_voltage = 6.5;
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->clearHistory();

    // Exactly at the 8.0 V recovery threshold: comparison is strictly above, no exit
    this->m_voltage = 8.0;
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // Below threshold: no exit
    this->m_voltage = 7.5;
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(0);

    // Just above threshold: automatic exit, switches on, NORMAL broadcast
    this->clearHistory();
    this->m_voltage = 8.0625;  // exactly representable as F32
    this->tick(1);
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeExit(0, 8.0625f);
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_modeChanged_SIZE(1);
    ASSERT_from_modeChanged(0, Components::SystemMode::NORMAL);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // The safe mode entry count survives the recovery (counts entries, not state)
    ASSERT_TLM_SafeModeEntryCount_SIZE(1);
    ASSERT_TLM_SafeModeEntryCount(0, 1);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::NONE);
}

void ModeManagerTester ::testVoltageRecoveryDebounce() {
    this->setDebounceSeconds(3);

    // Enter safe mode with reason LOW_BATTERY (3 consecutive low seconds)
    this->m_voltage = 6.5;
    this->tick(3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->clearHistory();

    // 2 healthy seconds: not enough for the 3-second recovery debounce
    this->m_voltage = 8.5;
    this->tick(2);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(0);

    // A dip below the recovery threshold resets the recovery counter
    this->m_voltage = 7.5;
    this->tick(1);

    // 2 more healthy seconds: still not enough because the count restarted
    this->m_voltage = 8.5;
    this->tick(2);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // The 3rd consecutive healthy second triggers the exit
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
}

void ModeManagerTester ::testNoAutoRecoveryForNonLowBatteryReasons() {
    this->setDebounceSeconds(1);

    // Safe mode entered by ground command must NOT auto-recover on voltage
    this->sendCmd_FORCE_SAFE_MODE(0, 1);
    this->clearHistory();

    this->m_voltage = 9.0;
    this->tick(5);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(0);
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testSequenceCompletionOk() {
    // An OK sequence completion logs success and forwards the full response
    this->invoke_to_completeSequence(0, 0x123, 7, Fw::CmdResponse(Fw::CmdResponse::OK));

    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_SafeModeSequenceCompleted_SIZE(1);
    ASSERT_from_sequenceDoneNotify_SIZE(1);
    ASSERT_from_sequenceDoneNotify(0, 0x123, 7, Fw::CmdResponse(Fw::CmdResponse::OK));
}

void ModeManagerTester ::testSequenceCompletionFailure() {
    // A failed sequence completion logs the response code and still forwards it
    this->invoke_to_completeSequence(0, 0x456, 8, Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));

    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_SafeModeSequenceFailed_SIZE(1);
    ASSERT_EVENTS_SafeModeSequenceFailed(0, Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));
    ASSERT_from_sequenceDoneNotify_SIZE(1);
    ASSERT_from_sequenceDoneNotify(0, 0x456, 8, Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));
}

void ModeManagerTester ::testCommandLossTriggersSafeModeAndWatchdogStop() {
    // Shrink the 3-day timeout to 3 seconds (3 rate group ticks)
    this->paramSet_COMM_LOSS_TIME(Fw::TimeIntervalValue(3, 0), Fw::ParamValid::VALID);
    this->component.loadParameters();

    // 2 ticks without a routed packet: below the timeout, nothing happens
    this->tick(2);
    ASSERT_EVENTS_CommandLossDetected_SIZE(0);
    ASSERT_from_stopWatchdog_SIZE(0);

    // The 3rd tick reaches the timeout: safe mode plus watchdog stop
    this->tick(1);
    ASSERT_EVENTS_SIZE(2);
    ASSERT_EVENTS_CommandLossDetected_SIZE(1);
    ASSERT_EVENTS_CommandLossDetected(0, 3);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "Loss of contact with ground");
    ASSERT_from_runSequence_SIZE(1);
    ASSERT_from_loadSwitchTurnOff_SIZE(8);
    ASSERT_from_stopWatchdog_SIZE(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // The debounce latch prevents re-triggering while contact is still lost
    this->tick(2);
    ASSERT_EVENTS_CommandLossDetected_SIZE(1);
    ASSERT_from_stopWatchdog_SIZE(1);

    this->clearHistory();
    this->sendCmd_GET_SAFE_MODE_REASON(0, 9);
    ASSERT_EVENTS_CurrentSafeModeReasonReading_SIZE(1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::COMMAND_LOSS);
}

void ModeManagerTester ::testPacketRoutedResetsCommandLossTimer() {
    this->paramSet_COMM_LOSS_TIME(Fw::TimeIntervalValue(3, 0), Fw::ParamValid::VALID);
    this->component.loadParameters();

    // 2 ticks, then a routed packet: the timer restarts
    this->tick(2);
    this->invoke_to_packetRouted(0);

    // 2 more ticks: only 2 seconds since the packet, no trigger
    this->tick(2);
    ASSERT_EVENTS_CommandLossDetected_SIZE(0);

    // The 3rd second since the packet triggers command loss
    this->tick(1);
    ASSERT_EVENTS_CommandLossDetected_SIZE(1);
    ASSERT_EVENTS_CommandLossDetected(0, 3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // packetRouted clears the debounce latch, so a second timeout power-cycles again. The component is
    // already in SAFE_MODE, so it is not re-entered: the entry count and reason stay as they were
    this->clearHistory();
    this->invoke_to_packetRouted(0);
    this->tick(3);
    ASSERT_EVENTS_CommandLossDetected_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(0);
    ASSERT_from_runSequence_SIZE(0);
    ASSERT_from_stopWatchdog_SIZE(1);
    ASSERT_TLM_SafeModeEntryCount_SIZE(3);
    ASSERT_TLM_SafeModeEntryCount(2, 1);
}

void ModeManagerTester ::testCommandLossInLowBatteryKeepsReason() {
    this->paramSet_COMM_LOSS_TIME(Fw::TimeIntervalValue(5, 0), Fw::ParamValid::VALID);
    this->setDebounceSeconds(1);

    // Low battery first
    this->m_voltage = 6.0;
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // Command loss while in LOW_BATTERY safe mode: power cycle, but no second entry and no new reason
    this->clearHistory();
    this->tick(4);
    ASSERT_EVENTS_CommandLossDetected_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(0);
    ASSERT_from_stopWatchdog_SIZE(1);
    ASSERT_from_runSequence_SIZE(0);
    this->sendCmd_GET_SAFE_MODE_REASON(0, 1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::LOW_BATTERY);
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.safeModeEntryCount, 1U);
    ASSERT_EQ(state.safeModeReason, static_cast<U8>(Components::SafeModeReason::LOW_BATTERY));

    // So voltage recovery still exits on its own
    this->clearHistory();
    this->m_voltage = 8.5;
    this->tick(1);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
}

void ModeManagerTester ::testFailedVoltageReadSkipsLowBatteryCheck() {
    this->setDebounceSeconds(3);

    // A failed read breaks a run of low readings: low, low, failed, low, low stays NORMAL
    this->m_voltage = 6.0;
    this->tick(2);
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(1);
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->tick(2);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);

    // A third consecutive valid low reading enters LOW_BATTERY; the failure count kept counting
    this->tick(1);
    ASSERT_TLM_VoltageReadFailures_SIZE(6);
    ASSERT_TLM_VoltageReadFailures(5, 1);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::LOW_BATTERY, 6.0f);
}

void ModeManagerTester ::testFailedReadsEnterBatteryUnknown() {
    this->setDebounceSeconds(3);

    // Two failed seconds, a good one, two more failed: no run reaches the debounce
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(2);
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->tick(1);
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(2);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);

    // The third consecutive failure enters safe mode with its own reason and runs the safe-mode sequence
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::BATTERY_UNKNOWN, 0.0f);
    ASSERT_EVENTS_EnteringSafeMode(0, "Battery voltage unreadable");
    ASSERT_from_runSequence_SIZE(1);
    ASSERT_TLM_CurrentSafeModeReason_SIZE(7);
    ASSERT_TLM_CurrentSafeModeReason(6, Components::SafeModeReason::BATTERY_UNKNOWN);

    // Good reads alone do not end it: the voltage must also clear the recovery threshold for the debounce
    this->clearHistory();
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->m_voltage = 7.5;
    this->tick(5);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->m_voltage = 8.2;
    this->tick(2);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(1);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(0);
}

void ModeManagerTester ::testGroundExitOverridesDeadSensor() {
    this->setDebounceSeconds(3);
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // The ground leaves safe mode while the reads still fail: the override starts and is reported immediately
    this->clearHistory();
    this->sendCmd_EXIT_SAFE_MODE(0, 0);
    ASSERT_CMD_RESPONSE(0, ModeManager::OPCODE_EXIT_SAFE_MODE, 0, Fw::CmdResponse::OK);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(1);
    ASSERT_EVENTS_BatteryUnknownOverride(0, true);
    ASSERT_TLM_BatteryUnknownOverride_SIZE(1);
    ASSERT_TLM_BatteryUnknownOverride(0, true);
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.batteryUnknownOverride, 1);

    // A dead sensor no longer traps the board: many failed seconds stay NORMAL
    this->tick(30);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);
    ASSERT_TLM_BatteryUnknownOverride_SIZE(31);
    ASSERT_TLM_BatteryUnknownOverride(30, true);

    // A clean reboot keeps the override
    this->invoke_to_prepareForReboot(0);
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.batteryUnknownOverride, 1);
    ASSERT_EQ(state.cleanShutdown, 1);

    // The first good read ends the override, so a later run of failures enters safe mode again
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->m_voltage = 8.0;
    this->tick(1);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(2);
    ASSERT_EVENTS_BatteryUnknownOverride(1, false);
    ASSERT_TLM_BatteryUnknownOverride_SIZE(33);
    ASSERT_TLM_BatteryUnknownOverride(31, false);
    ASSERT_TLM_BatteryUnknownOverride(32, false);
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::BATTERY_UNKNOWN, 0.0f);

    // Leaving safe mode with good reads sets no override
    this->clearHistory();
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->m_voltage = 7.0;
    this->tick(1);
    this->sendCmd_EXIT_SAFE_MODE(0, 0);
    ASSERT_CMD_RESPONSE(0, ModeManager::OPCODE_EXIT_SAFE_MODE, 0, Fw::CmdResponse::OK);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(0);
}

void ModeManagerTester ::testBatteryUnknownOverrideSurvivesReboot() {
    // The board rebooted cleanly in NORMAL after the ground overrode a dead sensor
    this->seedStateFile(static_cast<U8>(Components::SystemMode::NORMAL), 1,
                        static_cast<U8>(Components::SafeModeReason::NONE), 1, 1);
    this->bootFromPersistentState();
    this->setDebounceSeconds(3);
    this->clearHistory();

    // The override was restored, so the still-dead sensor does not send it back to safe mode
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(20);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);

    // A good read clears it, and the cleared flag is what the next boot reads
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->m_voltage = 8.0;
    this->tick(1);
    ASSERT_EVENTS_BatteryUnknownOverride(0, false);
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.batteryUnknownOverride, 0);
}

void ModeManagerTester ::testOldStateFilePaddingSetsNoOverride() {
    // Older firmware left the override byte as uninitialized padding
    this->seedStateFile(static_cast<U8>(Components::SystemMode::NORMAL), 1,
                        static_cast<U8>(Components::SafeModeReason::NONE), 1, 0xA5);
    this->bootFromPersistentState();
    this->setDebounceSeconds(3);
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
}

void ModeManagerTester ::testBatteryUnknownRestoredAfterReboot() {
    // The board lost power in BATTERY_UNKNOWN safe mode; it comes back there and still recovers on its own
    this->seedStateFile(static_cast<U8>(Components::SystemMode::SAFE_MODE), 1,
                        static_cast<U8>(Components::SafeModeReason::BATTERY_UNKNOWN), 0, 0);
    this->bootFromPersistentState();
    this->setDebounceSeconds(3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->m_voltage = 8.2;
    this->tick(3);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
}

void ModeManagerTester ::testBatteryUnknownOverrideClearPreservesCleanShutdown() {
    // Enter BATTERY_UNKNOWN and override it via EXIT_SAFE_MODE
    this->setDebounceSeconds(1);
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->sendCmd_EXIT_SAFE_MODE(0, 1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // Command COLD_RESET / STOP_WATCHDOG: prepareForReboot sets cleanShutdown = 1, then rateGroup1Hz keeps running
    // during the 44-60 s hardware watchdog countdown. A good INA219 read clears the override and must NOT clobber
    // cleanShutdown = 1 or write uninitialized struct padding to flash.
    this->clearHistory();
    this->invoke_to_prepareForReboot(0);
    this->m_voltageValid = Fw::Success::SUCCESS;
    this->m_voltage = 8.5;
    this->tick(1);

    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(1);
    ASSERT_EVENTS_BatteryUnknownOverride(0, false);

    ModeManager::PersistentState state = {};
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.mode, static_cast<U8>(Components::SystemMode::NORMAL));
    ASSERT_EQ(state.cleanShutdown, 1);
    ASSERT_EQ(state.batteryUnknownOverride, 0);

    // Verify all 4 padding bytes (interior bytes 1..3 and tail byte 11) are deterministically zeroed on flash
    U8 raw[sizeof(ModeManager::PersistentState)] = {};
    Os::File file;
    ASSERT_EQ(file.open(TEST_STATE_FILE, Os::File::OPEN_READ), Os::File::OP_OK);
    FwSizeType bytesRead = sizeof(raw);
    ASSERT_EQ(file.read(raw, bytesRead, Os::File::WaitType::WAIT), Os::File::OP_OK);
    file.close();
    ASSERT_EQ(bytesRead, static_cast<FwSizeType>(sizeof(raw)));
    ASSERT_EQ(raw[1], 0);
    ASSERT_EQ(raw[2], 0);
    ASSERT_EQ(raw[3], 0);
    ASSERT_EQ(raw[11], 0);

    // Simulated next boot must treat this as a clean shutdown, NOT an unintended reboot, and re-arm cleanShutdown = 0
    this->clearHistory();
    this->component.restorePersistentState();
    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.cleanShutdown, 0);
}

void ModeManagerTester ::testPreFirstTickExitAfterBatteryUnknownRebootLatchesOverride() {
    // Boot into persisted BATTERY_UNKNOWN safe mode and receive EXIT_SAFE_MODE before the first 1 Hz tick
    this->seedStateFile(static_cast<U8>(Components::SystemMode::SAFE_MODE), 1,
                        static_cast<U8>(Components::SafeModeReason::BATTERY_UNKNOWN), 0, 0);
    this->bootFromPersistentState();
    this->setDebounceSeconds(2);
    this->clearHistory();

    this->sendCmd_EXIT_SAFE_MODE(0, 1);
    ASSERT_CMD_RESPONSE(0, ModeManager::OPCODE_EXIT_SAFE_MODE, 1, Fw::CmdResponse::OK);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(1);
    ASSERT_EVENTS_BatteryUnknownOverride(0, true);
    ASSERT_TLM_BatteryUnknownOverride_SIZE(1);
    ASSERT_TLM_BatteryUnknownOverride(0, true);

    ModeManager::PersistentState state = {};
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.batteryUnknownOverride, 1);

    // Subsequent failed ticks must not push the board back into BATTERY_UNKNOWN
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(10);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);
}

void ModeManagerTester ::testSingleFailedTickInOtherSafeModeDoesNotLatchOverride() {
    this->setDebounceSeconds(3);
    this->sendCmd_FORCE_SAFE_MODE(0, 1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // A single unseen 1 s voltage read failure while in GROUND_COMMAND safe mode must not silently latch override
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(1);

    this->clearHistory();
    this->sendCmd_EXIT_SAFE_MODE(0, 2);
    ASSERT_CMD_RESPONSE(0, ModeManager::OPCODE_EXIT_SAFE_MODE, 2, Fw::CmdResponse::OK);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(0);
    ASSERT_TLM_BatteryUnknownOverride_SIZE(0);

    ModeManager::PersistentState state = {};
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.batteryUnknownOverride, 0);

    // If the sensor genuinely stays dead in NORMAL, debounce enters BATTERY_UNKNOWN so ground sees the fault
    this->tick(2);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::BATTERY_UNKNOWN, 0.0f);
}

void ModeManagerTester ::testZeroVoltageWithFailureEntersBatteryUnknown() {
    // A dead sensor returning 0.0 V alongside FAILURE status must enter BATTERY_UNKNOWN, never LOW_BATTERY
    this->setDebounceSeconds(3);
    this->m_voltage = 0.0;
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(3);

    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(1);
    ASSERT_EVENTS_AutoSafeModeEntry(0, Components::SafeModeReason::BATTERY_UNKNOWN, 0.0f);
    ASSERT_EVENTS_EnteringSafeMode(0, "Battery voltage unreadable");
}

void ModeManagerTester ::testBatteryUnknownOverrideSurvivesUnintendedReboot() {
    // Unintended reboot (cleanShutdown = 0 in NORMAL) while override is persisted: boots into SYSTEM_FAULT safe
    // mode and keeps the override active so exiting SYSTEM_FAULT does not re-emit the event or lose the override
    this->seedStateFile(static_cast<U8>(Components::SystemMode::NORMAL), 1,
                        static_cast<U8>(Components::SafeModeReason::NONE), 0, 1);
    this->bootFromPersistentState();
    this->setDebounceSeconds(2);

    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::SYSTEM_FAULT);

    ModeManager::PersistentState state = {};
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.batteryUnknownOverride, 1);
    ASSERT_EQ(state.cleanShutdown, 0);

    // Exiting SYSTEM_FAULT while sensor still fails preserves override without emitting a duplicate event
    this->clearHistory();
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(2);
    this->sendCmd_EXIT_SAFE_MODE(0, 1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_BatteryUnknownOverride_SIZE(0);

    this->tick(10);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_AutoSafeModeEntry_SIZE(0);
    ASSERT_TLM_BatteryUnknownOverride_SIZE(12);
    ASSERT_TLM_BatteryUnknownOverride(11, true);
}

void ModeManagerTester ::testFailedVoltageReadDoesNotAutoRecover() {
    this->setDebounceSeconds(1);
    this->m_voltage = 6.0;
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // A failed read that happens to return a high value must not end LOW_BATTERY safe mode
    this->m_voltage = 9.0;
    this->m_voltageValid = Fw::Success::FAILURE;
    this->tick(5);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    ASSERT_EVENTS_AutoSafeModeExit_SIZE(0);
}

void ModeManagerTester ::testDefaultModeParametersMatchFpp() {
    const ModeManager::ModeParameters params = this->component.getModeParameters();
    const ModeManager::ModeParameters defaults = ModeManager::defaultModeParameters();
    ASSERT_EQ(params.entryVoltage, defaults.entryVoltage);
    ASSERT_EQ(params.recoveryVoltage, defaults.recoveryVoltage);
    ASSERT_EQ(params.debounceSeconds, defaults.debounceSeconds);
    ASSERT_EQ(params.commLossSeconds, defaults.commLossSeconds);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(0);
}

void ModeManagerTester ::testEntryAtOrAboveRecoveryFallsBackToDefaults() {
    // entry 8.5 V >= recovery 8.0 V would flap NORMAL <-> SAFE every debounce period
    this->paramSet_SafeModeEntryVoltage(8.5f, Fw::ParamValid::VALID);
    this->setDebounceSeconds(1);
    this->m_voltage = 8.2;
    this->tick(15);

    // The defaults (6.7 V entry, 10 s debounce) hold instead, and the bad set is reported once
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
    ASSERT_EVENTS_ModeParametersInvalid(0, 8.5f, 8.0f, 1, ModeManager::defaultModeParameters().commLossSeconds);

    // Only the voltage group falls back: a valid shortened COMM_LOSS_TIME still applies
    this->paramSet_COMM_LOSS_TIME(Fw::TimeIntervalValue(20, 0), Fw::ParamValid::VALID);
    this->component.loadParameters();
    this->tick(5);
    ASSERT_EVENTS_CommandLossDetected_SIZE(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);
    this->sendCmd_GET_SAFE_MODE_REASON(0, 1);
    ASSERT_EVENTS_CurrentSafeModeReasonReading(0, Components::SafeModeReason::COMMAND_LOSS);
    this->sendCmd_EXIT_SAFE_MODE(0, 2);

    // The report is throttled to once until a valid set clears it; equal thresholds are invalid too
    this->tick(5);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
    this->paramSet_SafeModeEntryVoltage(6.7f, Fw::ParamValid::VALID);
    this->component.loadParameters();
    this->tick(1);
    this->clearHistory();
    this->paramSet_SafeModeEntryVoltage(8.0f, Fw::ParamValid::VALID);
    this->component.loadParameters();
    this->tick(1);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
}

void ModeManagerTester ::testZeroDebounceAndCommLossFallBackToDefaults() {
    this->setDebounceSeconds(0);
    this->m_voltage = 6.0;
    this->tick(9);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
    this->tick(1);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // A valid set clears the report; a zero COMM_LOSS_TIME is reported again and does not stop the watchdog,
    // which with a 0 s timeout would happen on the first tick of every boot
    this->setDebounceSeconds(10);
    this->tick(1);
    this->clearHistory();
    this->paramSet_COMM_LOSS_TIME(Fw::TimeIntervalValue(0, 500000), Fw::ParamValid::VALID);
    this->component.loadParameters();
    this->tick(5);
    ASSERT_from_stopWatchdog_SIZE(0);
    ASSERT_EVENTS_CommandLossDetected_SIZE(0);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
}

void ModeManagerTester ::testNonFiniteVoltageParamsFallBackToDefaults() {
    const F32 inf = std::numeric_limits<F32>::infinity();
    const F32 nan = std::numeric_limits<F32>::quiet_NaN();
    const ModeManager::ModeParameters defaults = ModeManager::defaultModeParameters();

    // -Inf entryVoltage would silently disable low-battery entry if accepted
    this->paramSet_SafeModeEntryVoltage(-inf, Fw::ParamValid::VALID);
    this->component.loadParameters();
    ModeManager::ModeParameters params = this->component.getModeParameters();
    ASSERT_EQ(params.entryVoltage, defaults.entryVoltage);
    ASSERT_EQ(params.recoveryVoltage, defaults.recoveryVoltage);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);

    // Restore valid params to clear throttle, then test +Inf recoveryVoltage
    this->paramSet_SafeModeEntryVoltage(defaults.entryVoltage, Fw::ParamValid::VALID);
    this->component.loadParameters();
    (void)this->component.getModeParameters();
    this->clearHistory();

    this->paramSet_SafeModeRecoveryVoltage(inf, Fw::ParamValid::VALID);
    this->component.loadParameters();
    params = this->component.getModeParameters();
    ASSERT_EQ(params.recoveryVoltage, defaults.recoveryVoltage);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);

    // Restore valid params to clear throttle, then test NaN entryVoltage
    this->paramSet_SafeModeRecoveryVoltage(defaults.recoveryVoltage, Fw::ParamValid::VALID);
    this->component.loadParameters();
    (void)this->component.getModeParameters();
    this->clearHistory();

    this->paramSet_SafeModeEntryVoltage(nan, Fw::ParamValid::VALID);
    this->component.loadParameters();
    params = this->component.getModeParameters();
    ASSERT_EQ(params.entryVoltage, defaults.entryVoltage);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
}

void ModeManagerTester ::testUninitModeParamsFallBackToDefaults() {
    // Constructed with deferBoot=true so loadParameters() has not run yet (all params are UNINIT)
    const ModeManager::ModeParameters defaults = ModeManager::defaultModeParameters();
    const ModeManager::ModeParameters params = this->component.getModeParameters();
    ASSERT_EQ(params.entryVoltage, defaults.entryVoltage);
    ASSERT_EQ(params.recoveryVoltage, defaults.recoveryVoltage);
    ASSERT_EQ(params.debounceSeconds, defaults.debounceSeconds);
    ASSERT_EQ(params.commLossSeconds, defaults.commLossSeconds);
    ASSERT_EVENTS_ModeParametersInvalid_SIZE(1);
}

void ModeManagerTester ::testPrepareForReboot() {
    // prepareForReboot logs the event without changing mode or driving switches
    this->invoke_to_prepareForReboot(0);

    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_PreparingForReboot_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);

    // The persisted record carries the clean-shutdown flag and current mode
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.cleanShutdown, 1);
    ASSERT_EQ(state.mode, static_cast<U8>(Components::SystemMode::NORMAL));
    ASSERT_EQ(state.safeModeEntryCount, 0u);

    // Simulated next boot: a clean shutdown must NOT be flagged as an
    // unintended reboot
    this->clearHistory();
    this->component.restorePersistentState();
    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(0);
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
}

void ModeManagerTester ::testRestoreUnintendedReboot() {
    // Seed a state file recording NORMAL mode without the clean-shutdown flag:
    // the on-disk signature of a crash/watchdog/power-loss reboot
    this->seedStateFile(static_cast<U8>(Components::SystemMode::NORMAL), 5,
                        static_cast<U8>(Components::SafeModeReason::NONE), 0);
    this->bootFromPersistentState();

    // The unintended reboot is detected and the component boots into safe
    // mode with reason SYSTEM_FAULT
    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "System fault (unintended reboot)");
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // The faces are never switched on: the fault entry only turns the
    // switches off and broadcasts the change
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_loadSwitchTurnOff_SIZE(8);
    ASSERT_from_modeChanged_SIZE(1);
    ASSERT_from_modeChanged(0, Components::SystemMode::SAFE_MODE);

    // Current behavior: the safe mode sequence is NOT run on boot-time entry
    // (runSafeModeSequence() is commented out in loadState: it crashed the
    // board when run this early)
    ASSERT_from_runSequence_SIZE(0);

    // The restored entry count (5) is incremented by the fault entry
    ASSERT_TLM_SafeModeEntryCount_SIZE(1);
    ASSERT_TLM_SafeModeEntryCount(0, 6);
    ASSERT_TLM_CurrentMode(0, 1);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::SYSTEM_FAULT);

    // The re-saved record reflects safe mode and re-arms crash detection
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.mode, static_cast<U8>(Components::SystemMode::SAFE_MODE));
    ASSERT_EQ(state.safeModeEntryCount, 6u);
    ASSERT_EQ(state.safeModeReason, static_cast<U8>(Components::SafeModeReason::SYSTEM_FAULT));
    ASSERT_EQ(state.cleanShutdown, 0);
}

void ModeManagerTester ::testRestoreCleanShutdown() {
    // A clean-shutdown record (as prepareForReboot writes) restores NORMAL
    this->seedStateFile(static_cast<U8>(Components::SystemMode::NORMAL), 3,
                        static_cast<U8>(Components::SafeModeReason::NONE), 1);
    this->bootFromPersistentState();

    // Quiet boot: no fault detection, no warnings
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);

    // The persisted entry count survives the reboot
    this->tick(1);
    ASSERT_TLM_SafeModeEntryCount_SIZE(1);
    ASSERT_TLM_SafeModeEntryCount(0, 3);

    // The clean-shutdown flag is re-armed (cleared) so a future crash is
    // detected as an unintended reboot
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.mode, static_cast<U8>(Components::SystemMode::NORMAL));
    ASSERT_EQ(state.safeModeEntryCount, 3u);
    ASSERT_EQ(state.cleanShutdown, 0);
}

void ModeManagerTester ::testRestoreNoStateFile() {
    // First boot: no state file exists
    this->bootFromPersistentState();

    // Defaults, quietly: DOESNT_EXIST is expected and logs no warning
    ASSERT_EVENTS_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);

    // A fresh unclean record is written so the next boot can detect a crash
    ModeManager::PersistentState state;
    ASSERT_TRUE(this->readStateFile(state));
    ASSERT_EQ(state.mode, static_cast<U8>(Components::SystemMode::NORMAL));
    ASSERT_EQ(state.safeModeEntryCount, 0u);
    ASSERT_EQ(state.cleanShutdown, 0);
}

void ModeManagerTester ::testRestoreSafeModeState() {
    // A persisted SAFE_MODE record (clean-shutdown flag is only evaluated for
    // NORMAL) restores safe mode without a fresh entry
    this->seedStateFile(static_cast<U8>(Components::SystemMode::SAFE_MODE), 2,
                        static_cast<U8>(Components::SafeModeReason::GROUND_COMMAND), 0);
    this->bootFromPersistentState();

    // Restore, not entry: switches off and the restore event, but no reboot
    // detection, no mode broadcast, no sequence, and no count increment
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode_SIZE(1);
    ASSERT_EVENTS_EnteringSafeMode(0, "State restored from persistent storage");
    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(0);
    ASSERT_from_loadSwitchTurnOff_SIZE(8);
    ASSERT_from_loadSwitchTurnOn_SIZE(0);
    ASSERT_from_modeChanged_SIZE(0);
    ASSERT_from_runSequence_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::SAFE_MODE);

    // Entry count and reason are preserved from the record
    this->tick(1);
    ASSERT_TLM_SafeModeEntryCount(0, 2);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::GROUND_COMMAND);
}

void ModeManagerTester ::testRestoreShortStateFile() {
    // A truncated state file (successful read, too few bytes)
    const U8 shortData[3] = {2, 0, 0};
    this->seedRawStateFile(shortData, sizeof(shortData));
    this->bootFromPersistentState();

    // Defined behavior: load-read warning (read status itself is OP_OK = 0),
    // then defaults - NORMAL mode, zero count, switches on
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure(0, "load-read", 0);
    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);

    this->clearHistory();
    this->tick(1);
    ASSERT_TLM_SafeModeEntryCount(0, 0);
}

void ModeManagerTester ::testRestoreCorruptModeValue() {
    // A full-size record whose mode value (7) is outside SAFE_MODE..NORMAL
    this->seedStateFile(7, 9, static_cast<U8>(Components::SafeModeReason::LOW_BATTERY), 0);
    this->bootFromPersistentState();

    // Defined behavior: load-corrupt warning carrying the bad mode value,
    // then defaults - NORMAL mode, zero count, switches on; the corrupt
    // record's count and reason are discarded, not restored
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure(0, "load-corrupt", 7);
    ASSERT_EVENTS_UnintendedRebootDetected_SIZE(0);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);

    this->clearHistory();
    this->tick(1);
    ASSERT_TLM_SafeModeEntryCount(0, 0);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::NONE);
}

void ModeManagerTester ::testRestoreCorruptReasonValue() {
    // A valid SAFE_MODE record whose reason byte (8) is not a SafeModeReason
    this->seedStateFile(static_cast<U8>(Components::SystemMode::SAFE_MODE), 9, 8, 0);
    this->bootFromPersistentState();

    // Defined behavior: load-corrupt-reason warning carrying the bad byte, then
    // defaults, instead of asserting on the enum assignment every boot (#547)
    ASSERT_EVENTS_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure_SIZE(1);
    ASSERT_EVENTS_StatePersistenceFailure(0, "load-corrupt-reason", 8);
    ASSERT_EQ(this->invoke_to_getMode(0), Components::SystemMode::NORMAL);
    ASSERT_from_loadSwitchTurnOn_SIZE(6);
    ASSERT_from_loadSwitchTurnOff_SIZE(0);

    this->clearHistory();
    this->tick(1);
    ASSERT_TLM_SafeModeEntryCount(0, 0);
    ASSERT_TLM_CurrentSafeModeReason(0, Components::SafeModeReason::NONE);
}

// ----------------------------------------------------------------------
// Handler overrides for typed from ports
// ----------------------------------------------------------------------

F64 ModeManagerTester ::from_voltageGet_handler(FwIndexType portNum, Fw::Success& valid) {
    this->pushFromPortEntry_voltageGet(valid);
    valid = this->m_voltageValid;
    return this->m_voltage;
}

// ----------------------------------------------------------------------
// Helper functions
// ----------------------------------------------------------------------

void ModeManagerTester ::tick(U32 count) {
    for (U32 i = 0; i < count; i++) {
        this->invoke_to_run(0, 0);
    }
}

void ModeManagerTester ::setDebounceSeconds(U32 seconds) {
    this->paramSet_SafeModeDebounceSeconds(seconds, Fw::ParamValid::VALID);
    this->component.loadParameters();
}

void ModeManagerTester ::bootFromPersistentState() {
    // Mirror ReferenceDeploymentTopology.cpp: restorePersistentState() runs
    // after the ports are connected and BEFORE loadParameters()
    this->component.restorePersistentState();
    this->component.loadParameters();
}

void ModeManagerTester ::seedStateFile(U8 mode,
                                       U32 safeModeEntryCount,
                                       U8 safeModeReason,
                                       U8 cleanShutdown,
                                       U8 batteryUnknownOverride) {
    ModeManager::PersistentState state = {};
    state.batteryUnknownOverride = batteryUnknownOverride;
    state.mode = mode;
    state.safeModeEntryCount = safeModeEntryCount;
    state.safeModeReason = safeModeReason;
    state.cleanShutdown = cleanShutdown;
    this->seedRawStateFile(reinterpret_cast<const U8*>(&state), sizeof(state));
}

void ModeManagerTester ::seedRawStateFile(const U8* data, FwSizeType size) {
    Os::File file;
    ASSERT_EQ(file.open(TEST_STATE_FILE, Os::File::OPEN_CREATE, Os::File::OVERWRITE), Os::File::OP_OK);
    FwSizeType bytesWritten = size;
    ASSERT_EQ(file.write(data, bytesWritten, Os::File::WaitType::WAIT), Os::File::OP_OK);
    ASSERT_EQ(bytesWritten, size);
    file.close();
}

bool ModeManagerTester ::readStateFile(ModeManager::PersistentState& state) {
    Os::File file;
    if (file.open(TEST_STATE_FILE, Os::File::OPEN_READ) != Os::File::OP_OK) {
        return false;
    }
    FwSizeType bytesRead = sizeof(state);
    Os::File::Status status = file.read(reinterpret_cast<U8*>(&state), bytesRead, Os::File::WaitType::WAIT);
    file.close();
    return (status == Os::File::OP_OK) && (bytesRead == sizeof(state));
}

}  // namespace Components
