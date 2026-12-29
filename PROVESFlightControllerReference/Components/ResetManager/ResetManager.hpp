// ======================================================================
// \title  ResetManager.hpp
// \author nate
// \brief  hpp file for ResetManager component implementation class
// ======================================================================

#ifndef Components_ResetManager_HPP
#define Components_ResetManager_HPP

#include "PROVESFlightControllerReference/Components/ResetManager/ResetManagerComponentAc.hpp"

namespace Components {

class ResetManager final : public ResetManagerComponentBase {
  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct ResetManager object
    ResetManager(const char* const compName  //!< The component name
    );

    //! Destroy ResetManager object
    ~ResetManager();

    //! Clear FatalHandler's quick-fault counter right before the JP6-open COLD_RESET fallback MCU reboot
    void clearQuickFaultsForFallback();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for typed input ports
    // ----------------------------------------------------------------------

    //! Handler implementation for coldReset
    //!
    //! Port to invoke a cold reset
    void coldReset_handler(FwIndexType portNum  //!< The port number
                           ) override;

    //! Handler implementation for warmReset
    //!
    //! Port to invoke a warm reset
    void warmReset_handler(FwIndexType portNum  //!< The port number
                           ) override;

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    //! Handler implementation for command INJECT_FAULT
    //!
    //! Raise a fault on purpose; every kind must reboot the board into SYSTEM_FAULT safe mode
    void INJECT_FAULT_cmdHandler(FwOpcodeType opCode,               //!< The opcode
                                 U32 cmdSeq,                        //!< The command sequence number
                                 const Components::FaultKind& kind  //!< The fault to raise
                                 ) override;

    //! Handler implementation for command COLD_RESET
    //!
    //! Command to power-cycle the board through the external watchdog
    void COLD_RESET_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                               U32 cmdSeq            //!< The command sequence number
                               ) override;

    //! Handler implementation for command WARM_RESET
    //!
    //! Command to initiate a warm reset
    void WARM_RESET_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                               U32 cmdSeq            //!< The command sequence number
                               ) override;

  private:
    // ----------------------------------------------------------------------
    // Private helper methods
    // ----------------------------------------------------------------------

    //! Handler for cold reset
    void handleColdReset();

    //! Handler for warm reset
    void handleWarmReset();

    //! Signal ModeManager (clean shutdown) and every connected deframer (replay counter flush)
    void notifyPrepareForReboot();

    //! Signal every connected TcSecurityDeframer to persist its anti-replay counter
    void persistReplayCounters();
};

}  // namespace Components

#endif
