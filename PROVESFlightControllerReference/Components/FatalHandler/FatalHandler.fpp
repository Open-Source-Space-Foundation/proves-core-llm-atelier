module Components {

  @ Reboots the board on a FATAL event, and limits a fault reboot loop
  passive component FatalHandler {

    @ FATAL event receive port
    sync input port FatalReceive: Svc.FatalEvent

    @ Clears the fault reboot count and stops fault timers. ResetManager signals it before WARM_RESET
    @ and right before the COLD_RESET fallback MCU reboot (JP6 open)
    sync input port clearQuickFaults: Fw.Signal

    @ Stops fault timers and defers FATAL reboots while a COLD_RESET power cycle is counting down,
    @ without clearing the scratch count early
    sync input port deferFaultReboot: Fw.Signal

    @ A FATAL event came after QUICK_FAULT_LIMIT fault reboots, none followed by 10 minutes without a fault. The
    @ board stays up, in the SYSTEM_FAULT safe mode those reboots entered, so the ground can get in, and reboots
    @ after rebootInS in case the fault left a thread hung
    event FatalRebootSuppressed(
      fatalId: FwEventIdType @< Id of the FATAL event
      quickFaults: U32 @< Fault reboots counted since the last power cycle, commanded reset or 10 fault-free minutes
      rebootInS: U32 @< Seconds until the delayed reboot
    ) severity warning high id 0 format "FATAL {} not rebooting now: {} quick fault reboots already, rebooting in {} s" throttle 5

    @ Port for requesting the current time
    time get port timeCaller

    @ Port for sending textual representation of events
    text event port logTextOut

    @ Port for sending events to downlink
    event port logOut

  }

}
