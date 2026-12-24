module Components {
    constant DEFAULT_SEQ_NUM_WINDOW = 50000 # Also used when SEQ_NUM_WINDOW holds an out-of-range value

    @ FPP shadow-enum representing Components::PacketAuthenticator::AuthenticationStatus
    enum PacketAuthenticatorStatus {
        Authenticated,  @< Packet is authenticated
        VerifyError,    @< The packet HMAC did not match the expected value
    }

    @ FPP shadow-enum representing Components::PacketParser::Status
    enum PacketParserStatus {
        Ok,                        @< Packet was successfully parsed
        SpiParseError,             @< SPI could not be parsed from packet
        SequenceNumberParseError,  @< Sequence number could not be parsed from packet
        MacParseError,             @< MAC could not be parsed from packet
    }

    @ Component placed between the TcDeframer and SpacePacketDeframer components. It
    @ implements the TC ProcessSecurity flow of CCSDS 355.0-B-2: parse the Security
    @ Header and Trailer, validate the SPI and anti-replay sequence number, and verify
    @ the MAC. The verification result is recorded in the frame context
    @ (authenticated flag); policy enforcement (reject or bypass) is owned downstream
    @ by the router.
    passive component TcSecurityDeframer {

        ### Commands ###

        @ Command to get the current sequence number
        sync command GET_SEQ_NUM()

        @ Command to set the current sequence number
        sync command SET_SEQ_NUM(seq_num: U32)

        ### Telemetry ###

        @ Telemetry for the current sequence number, updated on each successfully authenticated packet.
        @ The value is persisted to its slot files on the run tick, not per packet.
        telemetry CurrentSequenceNumber : U32

        ### Events ###

        @ SequenceNumberGet returns the current in-memory sequence number in response to a command
        event SequenceNumberGet(seq_num: U32) severity activity high id 6 format "Sequence number is {}"

        @SequenceNumberReadFailed indicates that there was an error reading the sequence number from the file system
        event SequenceNumberReadFailed(status: Os.FileStatus) severity warning high id 14 format "Failed to read sequence number, error: {}" throttle 2

        @ SequenceNumberSet indicates that the sequence number was set to a specified value through a command
        event SequenceNumberSet(seq_num: U32) severity activity high id 7 format "Sequence number set to {}"

        @ SequenceNumberWriteFailed indicates that there was an error writing the sequence number to file
        event SequenceNumberWriteFailed(status: Os.FileStatus) severity warning high id 8 format "Failed to write sequence number, error: {}" throttle 2

        @ SequenceNumberInvalid indicates that a received packet had a sequence number that was outside of the acceptable window
        event SequenceNumberInvalid(packet_seq_num: U32, seq_num: U32, window: U32) severity warning high id 2 format "Sequence number less than last accepted or out of window: Received={}, LastAccepted={}, Window={}" throttle 2

        @ AuthenticationFailed indicates that a received packet failed authentication
        event AuthenticationFailed(auth_status: PacketAuthenticatorStatus, rc: I32) severity warning high id 1 format "Authentication failed: Status={}, PSA Return Code={}" throttle 2

        @ ParsingFailed indicates that there was an error parsing a received packet
        event ParsingFailed(parse_status: PacketParserStatus) severity warning high id 3 format "Parsing failed: {}" throttle 2

        @ SpiInvalid indicates that a received packet had an invalid SPI value
        event SpiInvalid(packet_spi: U32) severity warning high id 4 format "SPI invalid: Received={}" throttle 2

        @ SequenceNumberWindowInvalid indicates that SEQ_NUM_WINDOW is outside 1..2^31-1 and the default is used instead
        event SequenceNumberWindowInvalid(window: U32, used: U32) severity warning high id 15 format "SEQ_NUM_WINDOW {} is out of range 1..2147483647, using {}" throttle 2

        @ SequenceNumberRestoredAhead indicates that a stored sequence number was unreadable at boot, so the counter resumed ahead of every frame it may have accepted; ground must resynchronize (make sync-sequence-number)
        event SequenceNumberRestoredAhead(seq_num: U32) severity warning high id 16 format "Stored sequence number unreadable, resumed ahead at {}; resynchronize ground"

        ### Parameters ###

        @ Parameter for the sequence numbers window size, used to prevent replay attacks. The window allows no reuse of previous sequence numbers but allows for new sequence numbers to be accepted within the window size
        @ Valid range 1..2^31-1; an out-of-range value is ignored in favor of the default. A PRM_SET takes effect at once.
        param SEQ_NUM_WINDOW : U32 default DEFAULT_SEQ_NUM_WINDOW

        ### Ports ###

        @ Port receiving frames from TcDeframer: [Security Header | Data Field | Security Trailer]
        guarded input port dataIn: Svc.ComDataWithContext

        @ Port forwarding the Data Field to SpacePacketDeframer with the authenticated flag set in the context
        output port dataOut: Svc.ComDataWithContext

        @ Port returning ownership of structurally invalid frames back to TcDeframer
        output port dataReturnOut: Svc.ComDataWithContext

        @ Port receiving back ownership of buffers sent on dataOut
        sync input port dataReturnIn: Svc.ComDataWithContext

        @ Rate-group tick (1 Hz in the reference deployment) that persists the in-memory sequence number to its slot files
        @ when it has changed since the last successful write. Sync rather than guarded so the
        @ filesystem write never blocks frame processing on dataIn.
        sync input port run: Svc.Sched

        @ Signalled by ResetManager/Watchdog before an intentional reboot. Flushes the in-memory sequence
        @ number to its slot files so the frame that commanded the reboot is not replayable after it.
        sync input port prepareForReboot: Fw.Signal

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

        @ Port to return the value of a parameter
        param get port prmGetOut

        @Port to set the value of a parameter
        param set port prmSetOut

    }
}
