module Components {
    @ Read free space
    passive component FsSpace {

        ##############################################################################
        #### Uncomment the following examples to start customizing your component ####
        ##############################################################################

        @ Free disk space telemetry channel
        telemetry FreeSpace: FwSizeType

        @ Total disk space telemetry channel
        telemetry TotalSpace: FwSizeType

        @ The free-space read failed, so FreeSpace and TotalSpace still hold the last good values
        event FreeSpaceReadFailed(path: string size 80, status: Os.FileSystemStatus) \
            severity warning low \
            format "Free-space read of {} failed: {}" \
            throttle 1

        sync input port run: Svc.Sched

        ###############################################################################
        # Standard AC Ports: Required for Channels, Events, Commands, and Parameters  #
        ###############################################################################
        @ Port for requesting the current time
        time get port timeCaller

        @ Port for sending telemetry channels to downlink
        telemetry port tlmOut

        @ Port for sending events to downlink
        event port logOut

        @ Port for sending textual representation of events
        text event port logTextOut

    }
}
