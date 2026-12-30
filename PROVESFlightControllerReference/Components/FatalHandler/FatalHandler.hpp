// ======================================================================
// \title  FatalHandlerImpl.hpp
// \author mstarch
// \brief  hpp file for FatalHandler component implementation class
//
// \copyright
// Copyright 2009-2015, by the California Institute of Technology.
// ALL RIGHTS RESERVED.  United States Government Sponsorship
// acknowledged.
//
// ======================================================================

#ifndef FatalHandler_HPP
#define FatalHandler_HPP

#include "PROVESFlightControllerReference/Components/FatalHandler/FatalHandlerComponentAc.hpp"

namespace Components {

class FatalHandler final : public FatalHandlerComponentBase {
  public:
    // ----------------------------------------------------------------------
    // Construction, initialization, and destruction
    // ----------------------------------------------------------------------

    //! Construct object FatalHandler
    //!
    FatalHandler(const char* const compName /*!< The component name*/
    );

    //! Destroy object FatalHandler
    //!
    ~FatalHandler();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for user-defined typed input ports
    // ----------------------------------------------------------------------

    //! Handler implementation for FatalReceive
    //!
    void FatalReceive_handler(const FwIndexType portNum, /*!< The port number*/
                              FwEventIdType Id           /*!< The ID of the FATAL event*/
                              ) override;

    //! Handler for clearQuickFaults: clears the fault reboot count and stops fault timers
    void clearQuickFaults_handler(const FwIndexType portNum /*!< The port number*/) override;

    //! Handler for deferFaultReboot: stops fault timers and defers FATAL reboots during COLD_RESET
    void deferFaultReboot_handler(const FwIndexType portNum /*!< The port number*/) override;
};

}  // namespace Components

#endif
