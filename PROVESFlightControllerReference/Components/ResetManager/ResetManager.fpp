module Components {
    @ Kind of fault INJECT_FAULT raises, to prove that each fault path reboots the board
    enum FaultKind {
        FATAL_EVENT = 0 @< A FATAL event, handled by FatalHandler
        FAILED_ASSERT = 1 @< A failed FW_ASSERT
        KERNEL_PANIC = 2 @< A Zephyr kernel fatal error (k_panic)
        STACK_OVERFLOW = 3 @< A thread stack overflow, caught by the hardware stack guard
    }

    @ Component to soft reset the satellite
    passive component ResetManager {

        @ Command to power-cycle the board: stop feeding the external watchdog so it cuts power,
        @ and reset the MCU after COLD_RESET_FALLBACK_MS if no watchdog is fitted (JP6 open)
        sync command COLD_RESET()

        @ Command to initiate a warm reset
        sync command WARM_RESET()

        @ Event indicating that a cold reset has been initiated
        event INITIATE_COLD_RESET() severity activity high id 0 format "Initiating cold reset: watchdog power cycle in ~44 s, MCU reset at 60 s if JP6 is open"

        @ Event indicating that a warm reset has been initiated
        event INITIATE_WARM_RESET() severity activity high id 1 format "Initiating warm reset"

        @ Command to raise a fault on purpose. Every kind must reboot the board into SYSTEM_FAULT safe mode.
        @ Only builds with CONFIG_PROVES_FAULT_INJECTION (native_sim) raise it; flight builds refuse it.
        sync command INJECT_FAULT(kind: FaultKind)

        @ A fault is about to be injected
        event FaultInjected(kind: FaultKind) severity warning high id 2 format "Injecting fault {}"

        @ The FATAL raised by INJECT_FAULT(FATAL_EVENT)
        event InjectedFatal() severity fatal id 3 format "Injected FATAL"

        @ The injected fault returned instead of rebooting the board
        event FaultNotTriggered(kind: FaultKind) severity warning high id 4 format "Fault {} did not reboot the board"

        @ INJECT_FAULT refused: this build has no CONFIG_PROVES_FAULT_INJECTION
        event FaultInjectionDisabled() severity warning low id 5 format "Fault injection is not built into this image"

        @ Port to invoke a cold reset
        sync input port coldReset: Fw.Signal

        @ Port to invoke a warm reset
        sync input port warmReset: Fw.Signal

        @ Ports notified before reboot so components can persist state (ModeManager sets its clean
        @ shutdown flag; TcSecurityDeframer instances flush the anti-replay sequence number)
        output port prepareForReboot: [3] Fw.Signal

        @ Ports that make the TcSecurityDeframer instances persist their anti-replay counter before INJECT_FAULT,
        @ so the captured INJECT_FAULT frame cannot be replayed after the reboot. Not prepareForReboot: that would
        @ also mark a clean shutdown, and the fault must boot into SYSTEM_FAULT safe mode.
        output port persistReplayCounter: [2] Fw.Signal

        @ Port to stop feeding the external watchdog, which then power-cycles the board
        output port stopWatchdog: Fw.Signal

        @ Port to clear FatalHandler's fault reboot count before a commanded reset, so the ground can re-arm fast
        @ fault reboots without a power cycle
        output port clearQuickFaults: Fw.Signal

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

    }
}
