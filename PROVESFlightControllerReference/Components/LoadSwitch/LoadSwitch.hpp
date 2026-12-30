// ======================================================================
// \title  LoadSwitch.hpp
// \author Moises, sarah
// \brief  hpp file for LoadSwitch component implementation class
// ======================================================================

#ifndef Components_LoadSwitch_HPP
#define Components_LoadSwitch_HPP

#include "PROVESFlightControllerReference/Components/LoadSwitch/LoadSwitchComponentAc.hpp"

namespace Components {

class LoadSwitch final : public LoadSwitchComponentBase {
  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct LoadSwitch object
    LoadSwitch(const char* const compName  //!< The component name
    );

    //! Destroy LoadSwitch object
    ~LoadSwitch();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    //! Handler implementation for command TURN_ON
    void TURN_ON_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                            U32 cmdSeq            //!< The command sequence number
                            ) override;

    //! Handler implementation for command TURN_OFF
    void TURN_OFF_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                             U32 cmdSeq            //!< The command sequence number
                             ) override;

    //! Handler implementation for command GET_IS_ON
    void GET_IS_ON_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                              U32 cmdSeq            //!< The command sequence number
                              ) override;

    //! Handler implementation for turnOn
    void turnOn_handler(FwIndexType portNum  //!< The port number
                        ) override;

    //! Handler implementation for turnOff
    void turnOff_handler(FwIndexType portNum  //!< The port number
                         ) override;

    // ----------------------------------------------------------------------
    // Private helper methods
    // ----------------------------------------------------------------------

    //! Drive the switch to the requested state. The pin is written every time, so a failed or wrong read never
    //! turns a TURN_OFF into a no-op. FAILURE only when the GPIO write fails.
    Fw::Success setLoadSwitchState(Fw::On state  //!< The desired state (ON or OFF)
    );

    //! Write the pin; false (after a StateWriteFailed event) when the GPIO write fails
    bool driveGpio(Fw::Logic level  //!< The level to write
    );

    //! Read the switch state; FAILURE (after a StateReadFailed event) when the GPIO read fails
    Fw::Success getLoadSwitchState(Fw::On& state  //!< The current state (ON or OFF)
    );

    // ----------------------------------------------------------------------
    // Private member variables
    // ----------------------------------------------------------------------

    bool m_stateKnown = false;         //!< True once driveGpio has succeeded at least once
    Fw::On m_lastState = Fw::On::OFF;  //!< Last successfully commanded switch state
};

}  // namespace Components

#endif
