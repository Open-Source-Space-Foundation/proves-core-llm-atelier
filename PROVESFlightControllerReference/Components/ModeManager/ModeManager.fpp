module Components {

    @ Default safe mode voltage and timing parameter values (shared with C++ via FppConstantsAc.hpp)
    constant DEFAULT_SAFE_MODE_ENTRY_VOLTAGE = 6.7
    constant DEFAULT_SAFE_MODE_RECOVERY_VOLTAGE = 8.0
    constant DEFAULT_SAFE_MODE_DEBOUNCE_SECONDS = 10
    constant DEFAULT_COMM_LOSS_TIME_SECONDS = 3 * 60 * 60 * 24

    @ System mode enumeration
    enum SystemMode {
        SAFE_MODE = 1 @< Safe mode with non-critical components powered off
        NORMAL = 2 @< Normal operational mode
    }

    @ Reason for entering safe mode (used for recovery decision logic)
    enum SafeModeReason {
        NONE = 0 @< Not in safe mode or reason cleared
        LOW_BATTERY = 1 @< Entered due to low voltage condition
        SYSTEM_FAULT = 2 @< Entered due to unintended reboot/system fault
        GROUND_COMMAND = 3 @< Entered via ground command
        EXTERNAL_REQUEST = 4 @< Entered via external component request
        LORA = 5 @< Entered due to LoRa communication timeout or fault
        COMMAND_LOSS = 6 @< Entered due to loss of contact with ground
        BATTERY_UNKNOWN = 7 @< Entered because the battery voltage could not be read
    }

    @ Port for notifying about mode changes
    port SystemModeChanged(mode: SystemMode)

    @ Port for querying the current system mode
    port GetSystemMode -> SystemMode

    @ Port for forcing safe mode with a reason
    @ Pass NONE as reason to default to EXTERNAL_REQUEST
    port ForceSafeModeWithReason(reason: SafeModeReason)

    @ Component to manage system modes and orchestrate safe mode transitions
    @ based on voltage, watchdog faults, and communication timeouts.
    @ Every handler that reads or changes the mode is guarded, so the rate group,
    @ command dispatcher and reboot callers take one lock and transitions run one at a time.
    passive component ModeManager {

        # ----------------------------------------------------------------------
        # Input Ports
        # ----------------------------------------------------------------------

        @ Port receiving calls from the rate group (1Hz)
        guarded input port run: Svc.Sched

        @ Port receiving completion status of the safe mode sequence
        sync input port completeSequence: Fw.CmdResponse

        @ Port to force safe mode entry (callable by other components)
        @ Accepts SafeModeReason - pass NONE to default to EXTERNAL_REQUEST
        guarded input port forceSafeMode: Components.ForceSafeModeWithReason

        @ Port to query the current system mode
        sync input port getMode: Components.GetSystemMode

        @ Port called before intentional reboot to set clean shutdown flag
        guarded input port prepareForReboot: Fw.Signal

        @ Port receiving a signal when any packet has been routed by ProvesRouter
        @ Resets the command loss timer
        sync input port packetRouted: Fw.Signal

        # ----------------------------------------------------------------------
        # Output Ports
        # ----------------------------------------------------------------------

        @ Port to notify other components of mode changes (with current mode)
        output port modeChanged: [1] Components.SystemModeChanged

        @ Port for dispatching the safe mode command sequence
        output port runSequence: Svc.CmdSeqIn

        @ Passthrough of safeModeSeq.seqDone for listeners that also need completion status
        output port sequenceDoneNotify: Fw.CmdResponse

        @ Ports to turn on the 6 face LoadSwitch instances on safe-mode exit (MM0006).
        @ Payload switches have no turn-on port: ModeManager never powers a payload.
        output port loadSwitchTurnOn: [6] Fw.Signal

        @ Ports to turn off LoadSwitch instances (6 face switches + 2 payload switches)
        output port loadSwitchTurnOff: [8] Fw.Signal

        @ Port to get system voltage from INA219 manager; FAILURE readings skip low-battery checks and debounce BATTERY_UNKNOWN
        output port voltageGet: Drv.VoltageGet

        @ Port to stop the watchdog, triggering a hardware power cycle
        output port stopWatchdog: Fw.Signal

        # ----------------------------------------------------------------------
        # Commands
        # ----------------------------------------------------------------------

        @ Command to force system into safe mode
        guarded command FORCE_SAFE_MODE()

        @ Command to manually exit safe mode
        @ An OK no-op when already in NORMAL mode
        guarded command EXIT_SAFE_MODE()

        @ Command to get the current system mode
        guarded command GET_CURRENT_MODE()

        @ Command to get the current safe mode reason
        guarded command GET_SAFE_MODE_REASON()

        # ----------------------------------------------------------------------
        # Events
        # ----------------------------------------------------------------------

        @ Event emitted when entering safe mode
        event EnteringSafeMode(
            reason: string size 100 @< Reason for entering safe mode
        ) \
            severity warning high \
            format "ENTERING SAFE MODE: {}"

        @ Event emitted when exiting safe mode
        event ExitingSafeMode() \
            severity activity high \
            format "Exiting safe mode"

        @ Event emitted when safe mode is manually commanded
        event ManualSafeModeEntry() \
            severity activity high \
            format "Safe mode entry commanded manually"

        @ Event emitted when external fault is detected
        event ExternalFaultDetected() \
            severity warning high \
            format "External fault detected - external component forced safe mode"

        @ Event emitted when state persistence fails
        event StatePersistenceFailure(
            operation: string size 20 @< Operation that failed (save/load)
            status: I32 @< File operation status code
        ) \
            severity warning low \
            format "State persistence {} failed with status {}"

        @ Event emitted when automatically entering safe mode due to low or unreadable battery voltage
        event AutoSafeModeEntry(
            reason: SafeModeReason @< Reason for entering safe mode
            voltage: F32 @< Voltage that triggered the entry (0 if N/A)
        ) \
            severity warning high \
            format "AUTO SAFE MODE ENTRY: reason={} voltage={}V"

        @ Event emitted when automatically exiting safe mode due to voltage recovery
        event AutoSafeModeExit(
            voltage: F32 @< Voltage that triggered recovery
        ) \
            severity activity high \
            format "AUTO SAFE MODE EXIT: Voltage recovered to {}V"

        @ Event emitted when unintended reboot is detected
        event UnintendedRebootDetected() \
            severity warning high \
            format "UNINTENDED REBOOT DETECTED: Entering safe mode"

        @ Event emitted when preparing for intentional reboot
        event PreparingForReboot() \
            severity activity high \
            format "Preparing for intentional reboot - setting clean shutdown flag"


        @ this->log_ACTIVITY_HI_SafeModeSequenceCompleted();
        event SafeModeSequenceCompleted() \
            severity activity high \
            format "Safe Mode Radio Sequence Completed"

        @ this->log_WARNING_LO_SafeModeSequenceFailed(response);
        event SafeModeSequenceFailed(
            response: Fw.CmdResponse @< Response code
        ) \
            severity warning low \
            format "Safe Mode Radio Sequence Failed: {}"

        event SafeModeRequestIgnored() \
            severity warning low \
            format "SafeMode Request Ignored: Already in Safe Mode"

        @ Event for reporting current mode
        event CurrentModeReading(mode: SystemMode) \
            severity activity low \
            format "Current mode: {}"

        @ Event for reporting current safe mode reason
        event CurrentSafeModeReasonReading(reason: SafeModeReason) \
            severity activity low \
            format "Current safe mode reason: {}"

        @ Event emitted when command loss timeout expires and safe mode is being entered
        event CommandLossDetected(
            duration: U32 @< Seconds since last authenticated packet
        ) \
            severity warning high \
            format "Command loss detected after {} seconds without contact"

        @ Event emitted when stored mode parameters break their bounds and the defaults are used instead
        event ModeParametersInvalid(
            entryVoltage: F32 @< SafeModeEntryVoltage as stored
            recoveryVoltage: F32 @< SafeModeRecoveryVoltage as stored
            debounceSeconds: U32 @< SafeModeDebounceSeconds as stored
            commLossSeconds: U32 @< COMM_LOSS_TIME seconds as stored
        ) \
            severity warning high \
            format "Mode parameters invalid (entry={}V recovery={}V debounce={}s comm loss={}s) - defaults in use for the invalid group" \
            throttle 1

        @ The ground left BATTERY_UNKNOWN safe mode while no valid battery read has been seen (enabled), or a read
        @ succeeded again (disabled). While enabled, failed reads do not re-enter safe mode.
        event BatteryUnknownOverride(
            enabled: bool @< Whether failed reads are being ignored
        ) \
            severity warning low \
            format "Battery-unknown override enabled: {}"

        # ----------------------------------------------------------------------
        # Telemetry
        # ----------------------------------------------------------------------

        @ Current system mode
        telemetry CurrentMode: U8

        @ Number of times safe mode has been entered
        telemetry SafeModeEntryCount: U32

        @ Current safe mode reason (NONE if not in safe mode)
        telemetry CurrentSafeModeReason: SafeModeReason

        @ Ticks since boot whose system voltage read failed; the low-battery checks were skipped on those ticks
        telemetry VoltageReadFailures: U32

        @ True while failed battery reads are ignored because the ground left BATTERY_UNKNOWN safe mode
        telemetry BatteryUnknownOverride: bool

        # ----------------------------------------------------------------------
        # Parameters
        # ----------------------------------------------------------------------

        @ Voltage threshold for safe mode entry (V)
        param SafeModeEntryVoltage: F32 default DEFAULT_SAFE_MODE_ENTRY_VOLTAGE

        @ Voltage threshold for safe mode recovery (V); must be above SafeModeEntryVoltage
        param SafeModeRecoveryVoltage: F32 default DEFAULT_SAFE_MODE_RECOVERY_VOLTAGE

        @ Debounce time for voltage transitions (seconds); must be at least 1
        param SafeModeDebounceSeconds: U32 default DEFAULT_SAFE_MODE_DEBOUNCE_SECONDS

        param SAFEMODE_SEQUENCE_FILE: string default "/seq/enter_safe.bin"

        @ Time (in seconds) without an authenticated packet before triggering command loss safe mode
        @ Default: 3 days = 3*60*60*24. Must be at least 1 second
        param COMM_LOSS_TIME: Fw.TimeIntervalValue default {seconds = DEFAULT_COMM_LOSS_TIME_SECONDS, useconds = 0}

        ###############################################################################
        # Standard AC Ports: Required for Channels, Events, Commands, and Parameters  #
        ###############################################################################
        @ Port for requesting the current time
        time get port timeCaller

        @ Port for sending command registrations
        command reg port cmdRegOut

        @ Port for receiving commands
        command recv port cmdIn

        @ Port for sending command responses
        command resp port cmdResponseOut

        @ Port for sending textual representation of events
        text event port logTextOut

        @ Port for sending events to downlink
        event port logOut

        @ Port for sending telemetry channels to downlink
        telemetry port tlmOut

        @ Port for getting parameter values
        param get port prmGetOut

        @ Port for setting parameter values
        param set port prmSetOut

    }
}
