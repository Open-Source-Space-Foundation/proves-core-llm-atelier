// ======================================================================
// \title  ModeManager.cpp
// \author Auto-generated
// \brief  cpp file for ModeManager component implementation class
// ======================================================================

#include "PROVESFlightControllerReference/Components/ModeManager/ModeManager.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Fw/Time/Time.hpp"
#include "Fw/Types/Assert.hpp"
#include "ModeManager.hpp"

namespace Components {

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

ModeManager ::ModeManager(const char* const compName)
    : ModeManagerComponentBase(compName),
      m_mode(SystemMode::NORMAL),
      m_safeModeEntryCount(0),
      m_safeModeReason(Components::SafeModeReason::NONE),
      m_safeModeVoltageCounter(0),
      m_recoveryVoltageCounter(0),
      m_commandLossCounter(0),
      m_commandLossDebounce(false),
      m_cleanShutdown(false),
      m_lastVoltageRead(VoltageReadStatus::NONE),
      m_voltageUnknownCounter(0),
      m_batteryUnknownOverride(false),
      m_voltageReadFailures(0) {
    // Compile-time verification that internal SystemMode enum matches FPP-generated enum
    static_assert(static_cast<U8>(SystemMode::SAFE_MODE) == static_cast<U8>(Components::SystemMode::SAFE_MODE),
                  "Internal SAFE_MODE value must match FPP enum");
    static_assert(static_cast<U8>(SystemMode::NORMAL) == static_cast<U8>(Components::SystemMode::NORMAL),
                  "Internal NORMAL value must match FPP enum");
}

ModeManager ::~ModeManager() {}

void ModeManager ::restorePersistentState() {
    this->loadState();
}

// ----------------------------------------------------------------------
// Handler implementations for user-defined typed input ports
// ----------------------------------------------------------------------

void ModeManager ::run_handler(FwIndexType portNum, U32 context) {
    {
        Os::ScopeLock lock(m_commandLossMutex);
        this->m_commandLossCounter++;  // keep track of seconds since last packet
    }

    // Get current voltage (used by mode-specific voltage monitoring)
    bool valid = false;
    F32 voltage = this->getCurrentVoltage(valid);
    if (!valid) {
        this->m_voltageReadFailures++;
        this->m_lastVoltageRead = VoltageReadStatus::FAILED;
    } else {
        this->m_lastVoltageRead = VoltageReadStatus::VALID;
        if (this->m_batteryUnknownOverride) {
            // The sensor answers again, so a later failure counts afresh
            this->setBatteryUnknownOverride(false, true);
        }
    }

    const ModeParameters params = this->getModeParameters();

    // Mode-specific voltage monitoring
    const SystemMode currentMode = this->m_mode.load();
    if (currentMode == SystemMode::NORMAL) {
        // Low-voltage protection for normal mode -> safe mode entry:
        // - Threshold: configurable via SafeModeEntryVoltage parameter (default 6.7V)
        // - Debounce: configurable via SafeModeDebounceSeconds parameter (default 10s)
        // Unknown battery state -> safe mode after the same debounce, unless the ground has overridden the sensor.
        // A failed read is not a low battery: it breaks the run of low readings and skips the check.
        if (!valid) {
            this->m_safeModeVoltageCounter = 0;
            if (!this->m_batteryUnknownOverride) {
                this->m_voltageUnknownCounter++;
                if (this->m_voltageUnknownCounter >= params.debounceSeconds) {
                    this->log_WARNING_HI_AutoSafeModeEntry(Components::SafeModeReason::BATTERY_UNKNOWN, 0.0f);
                    this->enterSafeMode(Components::SafeModeReason::BATTERY_UNKNOWN, SafeModeSequence::RUN);
                }
            }
        } else {
            this->m_voltageUnknownCounter = 0;
            if (voltage < params.entryVoltage) {
                this->m_safeModeVoltageCounter++;

                if (this->m_safeModeVoltageCounter >= params.debounceSeconds) {
                    this->log_WARNING_HI_AutoSafeModeEntry(Components::SafeModeReason::LOW_BATTERY, voltage);
                    this->enterSafeMode(Components::SafeModeReason::LOW_BATTERY, SafeModeSequence::RUN);
                }
            } else {
                this->m_safeModeVoltageCounter = 0;
            }
        }

        // Reset recovery counter when in normal mode
        this->m_recoveryVoltageCounter = 0;

    } else if (currentMode == SystemMode::SAFE_MODE) {
        // Auto-recovery from safe mode (only if reason is LOW_BATTERY or BATTERY_UNKNOWN):
        // - Threshold: configurable via SafeModeRecoveryVoltage parameter (default 8.0V)
        // - Debounce: configurable via SafeModeDebounceSeconds parameter (default 10s)
        // - Other reasons (SYSTEM_FAULT, GROUND_COMMAND, etc.) require manual EXIT_SAFE_MODE
        if (this->m_safeModeReason == Components::SafeModeReason::LOW_BATTERY ||
            this->m_safeModeReason == Components::SafeModeReason::BATTERY_UNKNOWN) {
            if (valid && voltage > params.recoveryVoltage) {
                this->m_recoveryVoltageCounter++;

                if (this->m_recoveryVoltageCounter >= params.debounceSeconds) {
                    this->log_ACTIVITY_HI_AutoSafeModeExit(voltage);
                    this->exitSafeMode();
                    this->m_recoveryVoltageCounter = 0;  // Reset counter
                }
            } else {
                // Voltage not recovered yet - reset counter
                this->m_recoveryVoltageCounter = 0;
            }
        }
        // Note: If reason is SYSTEM_FAULT, GROUND_COMMAND, or EXTERNAL_REQUEST, no auto-recovery

        // Reset safe mode entry counters when in safe mode
        this->m_safeModeVoltageCounter = 0;
        this->m_voltageUnknownCounter = 0;
    }

    // Check for command loss and trigger safe mode if timeout has expired
    this->commandLossCheck(params.commLossSeconds);

    // Update telemetry
    this->tlmWrite_CurrentMode(static_cast<U8>(this->m_mode.load()));
    this->tlmWrite_CurrentSafeModeReason(this->m_safeModeReason);
    this->tlmWrite_SafeModeEntryCount(this->m_safeModeEntryCount);
    this->tlmWrite_VoltageReadFailures(this->m_voltageReadFailures);
    this->tlmWrite_BatteryUnknownOverride(this->m_batteryUnknownOverride);
}

void ModeManager ::forceSafeMode_handler(FwIndexType portNum, const Components::SafeModeReason& reason) {
    // Force entry into safe mode (called by other components); a NONE reason means EXTERNAL_REQUEST
    Components::SafeModeReason effectiveReason = reason;
    if (reason == Components::SafeModeReason::NONE) {
        effectiveReason = Components::SafeModeReason::EXTERNAL_REQUEST;
    }
    if (this->m_mode.load() == SystemMode::SAFE_MODE) {
        this->log_WARNING_LO_SafeModeRequestIgnored();
        return;
    }
    this->log_WARNING_HI_ExternalFaultDetected();
    this->enterSafeMode(effectiveReason, SafeModeSequence::RUN);
}

void ModeManager ::runSafeModeSequence() {
    // run the safe mode sequence
    Fw::ParamValid is_valid;
    Fw::ParamString safe_mode_sequence = this->paramGet_SAFEMODE_SEQUENCE_FILE(is_valid);
    FW_ASSERT(is_valid == Fw::ParamValid::VALID || is_valid == Fw::ParamValid::DEFAULT);
    const Svc::SeqArgs no_args;
    this->runSequence_out(0, safe_mode_sequence, no_args);
}

void ModeManager ::completeSequence_handler(FwIndexType portNum,
                                            FwOpcodeType opCode,
                                            U32 cmdSeq,
                                            const Fw::CmdResponse& response) {
    (void)portNum;

    if (response == Fw::CmdResponse::OK) {
        // log that sequence completed successfully
        this->log_ACTIVITY_HI_SafeModeSequenceCompleted();
    } else {
        // log that sequence failed
        this->log_WARNING_LO_SafeModeSequenceFailed(response);
    }

    // Forward completion to other listeners (e.g. StartupManager active-sequence tracking)
    if (this->isConnected_sequenceDoneNotify_OutputPort(0)) {
        this->sequenceDoneNotify_out(0, opCode, cmdSeq, response);
    }
}

Components::SystemMode ModeManager ::getMode_handler(FwIndexType portNum) {
    // Return the current system mode
    // Convert internal C++ enum to FPP-generated enum type
    return static_cast<Components::SystemMode::T>(this->m_mode.load());
}

void ModeManager ::prepareForReboot_handler(FwIndexType portNum) {
    // Called before intentional reboot to set clean shutdown flag
    // This allows us to detect unintended reboots on next startup
    this->log_ACTIVITY_HI_PreparingForReboot();

    // Latch m_cleanShutdown so any subsequent state save before reboot (e.g. clearing
    // m_batteryUnknownOverride during a COLD_RESET / STOP_WATCHDOG countdown) preserves cleanShutdown = 1.
    this->m_cleanShutdown = true;
    this->writeState("shutdown-open", "shutdown-write");
}

void ModeManager ::packetRouted_handler(FwIndexType portNum) {
    Os::ScopeLock lock(m_commandLossMutex);
    this->m_commandLossCounter = 0;
    this->m_commandLossDebounce = false;
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void ModeManager ::FORCE_SAFE_MODE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    // Already in safe mode - idempotent success that keeps the original reason
    if (this->m_mode.load() == SystemMode::NORMAL) {
        this->log_ACTIVITY_HI_ManualSafeModeEntry();
        this->enterSafeMode(Components::SafeModeReason::GROUND_COMMAND, SafeModeSequence::RUN);
    }
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void ModeManager ::EXIT_SAFE_MODE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    // Already in NORMAL mode - idempotent success (older startup sequences send this on every boot)
    if (this->m_mode.load() == SystemMode::SAFE_MODE) {
        this->log_ACTIVITY_HI_ExitingSafeMode();
        if (this->m_safeModeReason == Components::SafeModeReason::BATTERY_UNKNOWN &&
            this->m_lastVoltageRead != VoltageReadStatus::VALID && !this->m_batteryUnknownOverride) {
            // The ground chose NORMAL from BATTERY_UNKNOWN while no valid read has been seen: a dead sensor
            // must not trap the board in BATTERY_UNKNOWN safe mode. exitSafeMode persists the override, so it
            // survives a reboot.
            this->setBatteryUnknownOverride(true, false);
        }
        this->exitSafeMode();
    }
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void ModeManager ::GET_CURRENT_MODE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    Components::SystemMode fppMode = static_cast<Components::SystemMode::T>(this->m_mode.load());
    this->log_ACTIVITY_LO_CurrentModeReading(fppMode);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void ModeManager ::GET_SAFE_MODE_REASON_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    this->log_ACTIVITY_LO_CurrentSafeModeReasonReading(this->m_safeModeReason);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

// ----------------------------------------------------------------------
// Private helper methods
// ----------------------------------------------------------------------

void ModeManager ::loadState() {
    this->m_cleanShutdown = false;
    this->m_lastVoltageRead = VoltageReadStatus::NONE;

    Os::File file;
    Os::File::Status status = file.open(STATE_FILE_PATH, Os::File::OPEN_READ);

    bool unintendedReboot = false;

    if (status == Os::File::OP_OK) {
        PersistentState state;
        FwSizeType size = sizeof(PersistentState);
        FwSizeType bytesRead = size;
        status = file.read(reinterpret_cast<U8*>(&state), bytesRead, Os::File::WaitType::WAIT);

        if (status == Os::File::OP_OK && bytesRead == sizeof(PersistentState)) {
            // Validate state data before restoring. The reason byte must be checked too: assigning an out-of-range
            // SafeModeReason asserts, and a torn write would then repeat that assert on every boot (#547).
            const bool modeValid = Components::SystemMode::isValid(state.mode);
            const bool reasonValid = Components::SafeModeReason::isValid(state.safeModeReason);
            if (modeValid && reasonValid) {
                // Valid mode and reason - restore state
                const SystemMode restoredMode = static_cast<SystemMode>(state.mode);
                this->m_mode.store(restoredMode);
                this->m_safeModeEntryCount = state.safeModeEntryCount;
                this->m_safeModeReason = static_cast<Components::SafeModeReason::T>(state.safeModeReason);
                // Files written before the override byte existed hold uninitialized padding there; only the
                // value this firmware writes counts, so stray padding rarely sets an override
                this->m_batteryUnknownOverride = (state.batteryUnknownOverride == 1);

                // Check for unintended reboot:
                // If cleanShutdown flag is NOT set (0) and we were in NORMAL mode,
                // this indicates an unintended reboot (crash, watchdog, power loss, etc.)
                if (state.cleanShutdown == 0 && restoredMode == SystemMode::NORMAL) {
                    unintendedReboot = true;
                }

                // Restore physical hardware state to match loaded mode
                if (restoredMode == SystemMode::SAFE_MODE) {
                    // Turn off non-critical components to match safe mode state
                    this->turnOffNonCriticalComponents();

                    // TODO: commented out because this crashes the board on boot
                    // run radio safe to match default safe params
                    // this->runSafeModeSequence();

                    // Log that we're restoring safe mode (not entering it fresh)
                    Fw::LogStringArg reasonStr("State restored from persistent storage");
                    this->log_WARNING_HI_EnteringSafeMode(reasonStr);
                } else if (!unintendedReboot) {
                    // NORMAL mode - power the faces. An unintended reboot skips this: it enters safe mode below,
                    // and the faces stay off instead of switching on and straight back off.
                    this->turnOnComponents();
                }
            } else {
                // Corrupted state (invalid mode or reason value) - use defaults; the op string names the bad byte
                Fw::LogStringArg opStr(modeValid ? "load-corrupt-reason" : "load-corrupt");
                this->log_WARNING_LO_StatePersistenceFailure(
                    opStr, static_cast<I32>(modeValid ? state.safeModeReason : state.mode));
                this->useDefaultState();
            }
        } else {
            // Read failed or file truncated - use defaults
            Fw::LogStringArg opStr("load-read");
            this->log_WARNING_LO_StatePersistenceFailure(opStr, static_cast<I32>(status));
            this->useDefaultState();
        }

        file.close();
    } else {
        this->useDefaultState();

        // Only log warning for unexpected errors, not for expected "file not found" on first boot
        if (status != Os::File::DOESNT_EXIST) {
            Fw::LogStringArg opStr("load-open");
            this->log_WARNING_LO_StatePersistenceFailure(opStr, static_cast<I32>(status));
        }
        // Note: DOESNT_EXIST is expected on first boot - no warning needed
    }

    // Handle unintended reboot detection AFTER basic state restoration
    // This ensures we enter safe mode due to system fault
    if (unintendedReboot) {
        // On unintended reboot, enter safe mode and run the safe mode sequence
        // (e.g., to reset radio parameters and enforce any transmit delay policy)
        this->log_WARNING_HI_UnintendedRebootDetected();
        // TODO: the sequence is skipped because running it this early crashes the board on boot
        this->enterSafeMode(Components::SafeModeReason::SYSTEM_FAULT, SafeModeSequence::SKIP);
    }

    // Clear clean shutdown flag for next boot detection
    // This ensures that if the system crashes before the next intentional reboot,
    // we'll detect it as an unintended reboot
    this->saveState();
}

void ModeManager ::useDefaultState() {
    this->m_mode.store(SystemMode::NORMAL);
    this->m_safeModeEntryCount = 0;
    this->m_safeModeReason = Components::SafeModeReason::NONE;
    this->m_batteryUnknownOverride = false;
    this->turnOnComponents();
}

void ModeManager ::saveState() {
    this->writeState("save-open", "save-write");
}

void ModeManager ::writeState(const char* openOp, const char* writeOp) {
    Os::File file;
    Os::File::Status status = file.open(STATE_FILE_PATH, Os::File::OPEN_CREATE, Os::File::OVERWRITE);

    if (status != Os::File::OP_OK) {
        // Log failure to open file, but allow component to continue
        Fw::LogStringArg opStr(openOp);
        this->log_WARNING_LO_StatePersistenceFailure(opStr, static_cast<I32>(status));
        return;
    }

    PersistentState state = {};
    state.mode = static_cast<U8>(this->m_mode.load());
    state.safeModeEntryCount = this->m_safeModeEntryCount;
    state.safeModeReason = static_cast<U8>(this->m_safeModeReason);
    state.cleanShutdown = this->m_cleanShutdown ? 1 : 0;
    state.batteryUnknownOverride = this->m_batteryUnknownOverride ? 1 : 0;

    FwSizeType bytesToWrite = sizeof(PersistentState);
    FwSizeType bytesWritten = bytesToWrite;
    Os::File::Status writeStatus = file.write(reinterpret_cast<U8*>(&state), bytesWritten, Os::File::WaitType::WAIT);

    // Check if write succeeded and correct number of bytes written
    if (writeStatus != Os::File::OP_OK || bytesWritten != bytesToWrite) {
        // Log failure but allow component to continue operating
        // This is critical - we don't want to crash during safe mode entry
        Fw::LogStringArg opStr(writeOp);
        this->log_WARNING_LO_StatePersistenceFailure(opStr, static_cast<I32>(writeStatus));
    }

    file.close();
}

void ModeManager ::setBatteryUnknownOverride(bool enabled, bool persist) {
    this->m_batteryUnknownOverride = enabled;
    this->log_WARNING_LO_BatteryUnknownOverride(enabled);
    this->tlmWrite_BatteryUnknownOverride(enabled);
    if (persist) {
        this->saveState();
    }
}

void ModeManager ::enterSafeMode(Components::SafeModeReason reason, SafeModeSequence sequence) {
    // The single NORMAL -> SAFE_MODE transition. A second entry would overwrite the reason and recount the entry.
    const SystemMode prevMode = this->m_mode.load();
    FW_ASSERT(prevMode == SystemMode::NORMAL, static_cast<FwAssertArgType>(prevMode));
    if (sequence == SafeModeSequence::RUN) {
        this->runSafeModeSequence();
    }
    this->m_mode.store(SystemMode::SAFE_MODE);
    this->m_safeModeEntryCount++;
    this->m_safeModeReason = reason;
    this->m_safeModeVoltageCounter = 0;
    this->m_voltageUnknownCounter = 0;

    // Build reason string for event log
    Fw::LogStringArg reasonStr;
    switch (reason) {
        case Components::SafeModeReason::LOW_BATTERY:
            reasonStr = "Low battery voltage";
            break;
        case Components::SafeModeReason::SYSTEM_FAULT:
            reasonStr = "System fault (unintended reboot)";
            break;
        case Components::SafeModeReason::GROUND_COMMAND:
            reasonStr = "Ground command";
            break;
        case Components::SafeModeReason::EXTERNAL_REQUEST:
            reasonStr = "External component request";
            break;
        case Components::SafeModeReason::LORA:
            reasonStr = "LoRa communication fault";
            break;
        case Components::SafeModeReason::COMMAND_LOSS:
            reasonStr = "Loss of contact with ground";
            break;
        case Components::SafeModeReason::BATTERY_UNKNOWN:
            reasonStr = "Battery voltage unreadable";
            break;
        default:
            reasonStr = "Unknown";
            break;
    }

    this->log_WARNING_HI_EnteringSafeMode(reasonStr);

    // Turn off non-critical components
    this->turnOffNonCriticalComponents();

    // Update telemetry
    this->tlmWrite_CurrentMode(static_cast<U8>(this->m_mode.load()));
    this->tlmWrite_SafeModeEntryCount(this->m_safeModeEntryCount);
    this->tlmWrite_CurrentSafeModeReason(this->m_safeModeReason);

    this->broadcastMode();

    // Save state
    this->saveState();
}

void ModeManager ::exitSafeMode() {
    // The single SAFE_MODE -> NORMAL transition; callers log why it happened
    const SystemMode prevMode = this->m_mode.load();
    FW_ASSERT(prevMode == SystemMode::SAFE_MODE, static_cast<FwAssertArgType>(prevMode));
    this->m_mode.store(SystemMode::NORMAL);
    this->m_safeModeReason = Components::SafeModeReason::NONE;  // Clear reason on exit

    // Turn on components (restore normal operation)
    this->turnOnComponents();

    // Update telemetry
    this->tlmWrite_CurrentMode(static_cast<U8>(this->m_mode.load()));
    this->tlmWrite_CurrentSafeModeReason(this->m_safeModeReason);

    this->broadcastMode();

    // Save state
    this->saveState();
}

void ModeManager ::broadcastMode() {
    const Components::SystemMode fppMode = static_cast<Components::SystemMode::T>(this->m_mode.load());
    for (FwIndexType i = 0; i < this->getNum_modeChanged_OutputPorts(); i++) {
        if (this->isConnected_modeChanged_OutputPort(i)) {
            this->modeChanged_out(i, fppMode);
        }
    }
}

void ModeManager ::turnOffNonCriticalComponents() {
    for (FwIndexType i = 0; i < this->getNum_loadSwitchTurnOff_OutputPorts(); i++) {
        if (!this->isConnected_loadSwitchTurnOff_OutputPort(i)) {
            continue;
        }
        this->loadSwitchTurnOff_out(i);
    }
}

void ModeManager ::turnOnComponents() {
    for (FwIndexType i = 0; i < this->getNum_loadSwitchTurnOn_OutputPorts(); i++) {
        if (!this->isConnected_loadSwitchTurnOn_OutputPort(i)) {
            continue;
        }
        this->loadSwitchTurnOn_out(i);
    }
}

F32 ModeManager ::getCurrentVoltage(bool& valid) {
    valid = false;
    if (!this->isConnected_voltageGet_OutputPort(0)) {
        return 0.0f;
    }
    Fw::Success readStatus = Fw::Success::FAILURE;
    const F64 voltage = this->voltageGet_out(0, readStatus);
    valid = (readStatus == Fw::Success::SUCCESS);
    return static_cast<F32>(voltage);
}

ModeManager::ModeParameters ModeManager ::defaultModeParameters() {
    return {static_cast<F32>(DEFAULT_SAFE_MODE_ENTRY_VOLTAGE), static_cast<F32>(DEFAULT_SAFE_MODE_RECOVERY_VOLTAGE),
            DEFAULT_SAFE_MODE_DEBOUNCE_SECONDS, DEFAULT_COMM_LOSS_TIME_SECONDS};
}

ModeManager::ModeParameters ModeManager ::getModeParameters() {
    const auto isUsable = [](Fw::ParamValid valid) {
        return (valid == Fw::ParamValid::VALID) || (valid == Fw::ParamValid::DEFAULT);
    };

    Fw::ParamValid entryValid;
    Fw::ParamValid recoveryValid;
    Fw::ParamValid debounceValid;
    Fw::ParamValid commLossValidStatus;

    ModeParameters params;
    params.entryVoltage = this->paramGet_SafeModeEntryVoltage(entryValid);
    params.recoveryVoltage = this->paramGet_SafeModeRecoveryVoltage(recoveryValid);
    params.debounceSeconds = this->paramGet_SafeModeDebounceSeconds(debounceValid);
    const Fw::TimeIntervalValue commLossPeriod = this->paramGet_COMM_LOSS_TIME(commLossValidStatus);
    params.commLossSeconds = commLossPeriod.get_seconds();

    // Entry at or above recovery flaps the mode every debounce period, non-finite voltages disable entry or
    // recovery, a zero debounce is no debounce and a zero COMM_LOSS_TIME power-cycles on the first tick of every
    // boot. prmDb keeps a bad set across reboots, so each invalid group (the three voltage parameters, or
    // COMM_LOSS_TIME) falls back to its defaults on its own.
    const bool voltageValid = isUsable(entryValid) && isUsable(recoveryValid) && isUsable(debounceValid) &&
                              std::isfinite(params.entryVoltage) && std::isfinite(params.recoveryVoltage) &&
                              (params.recoveryVoltage > params.entryVoltage) && (params.debounceSeconds >= 1);
    const bool commLossValid = isUsable(commLossValidStatus) && (params.commLossSeconds >= 1);
    if (voltageValid && commLossValid) {
        this->log_WARNING_HI_ModeParametersInvalid_ThrottleClear();
        return params;
    }
    this->log_WARNING_HI_ModeParametersInvalid(params.entryVoltage, params.recoveryVoltage, params.debounceSeconds,
                                               params.commLossSeconds);
    const ModeParameters defaults = defaultModeParameters();
    if (!voltageValid) {
        params.entryVoltage = defaults.entryVoltage;
        params.recoveryVoltage = defaults.recoveryVoltage;
        params.debounceSeconds = defaults.debounceSeconds;
    }
    if (!commLossValid) {
        params.commLossSeconds = defaults.commLossSeconds;
    }
    return params;
}

void ModeManager::commandLossCheck(U32 commLossSeconds) {
    bool triggered = false;
    U32 commandLossDuration = 0;
    {
        // Hold m_commandLossMutex only across counter/debounce access so enterSafeMode() I/O and
        // downstream port calls never stall packetRouted_handler
        Os::ScopeLock lock(this->m_commandLossMutex);
        if (this->m_commandLossCounter >= commLossSeconds && !this->m_commandLossDebounce) {
            // Debounce so we don't repeatedly re-trigger command loss behavior
            this->m_commandLossDebounce = true;
            commandLossDuration = this->m_commandLossCounter;
            triggered = true;
        }
    }

    if (!triggered) {
        return;
    }

    this->log_WARNING_HI_CommandLossDetected(commandLossDuration);

    // Already in safe mode: keep its reason (LOW_BATTERY and BATTERY_UNKNOWN must keep auto recovery)
    if (this->m_mode.load() == SystemMode::NORMAL) {
        this->enterSafeMode(Components::SafeModeReason::COMMAND_LOSS, SafeModeSequence::RUN);
    }

    // Stop the watchdog to trigger a hardware power cycle as a last resort for recovery
    this->stopWatchdog_out(0);
}

}  // namespace Components
