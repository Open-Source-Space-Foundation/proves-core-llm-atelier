// ======================================================================
// \title  DetumbleManager.hpp
// \brief  hpp file for DetumbleManager component implementation class
// ======================================================================

#ifndef Components_DetumbleManager_HPP
#define Components_DetumbleManager_HPP

#include <array>

#include "PROVESFlightControllerReference/Components/DetumbleManager/BDot.hpp"
#include "PROVESFlightControllerReference/Components/DetumbleManager/DetumbleManagerComponentAc.hpp"
#include "PROVESFlightControllerReference/Components/DetumbleManager/Magnetorquer.hpp"
#include "PROVESFlightControllerReference/Components/DetumbleManager/StrategySelector.hpp"

namespace Components {

class DetumbleManager final : public DetumbleManagerComponentBase {
  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct DetumbleManager object
    DetumbleManager(const char* const compName);

    //! Destroy DetumbleManager object
    ~DetumbleManager();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for typed input ports
    // ----------------------------------------------------------------------

    //! Handler implementation for run
    //!
    //! Run loop
    void run_handler(FwIndexType portNum,  //!< The port number
                     U32 context           //!< The call order
                     ) override;

    //! Handler implementation for setMode
    //!
    //! Port for disabling detumbling
    void setMode_handler(FwIndexType portNum,                  //!< The port number
                         const Components::DetumbleMode& mode  //!< Desired detumble mode
                         ) override;

    //! Handler implementation for systemModeChanged
    //!
    //! Port for receiving system mode change notifications
    void systemModeChanged_handler(FwIndexType portNum,  //!< The port number
                                   const Components::SystemMode& mode) override;

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    //! Handler implementation for command SET_MODE
    //!
    //! Command to set the operating mode
    void SET_MODE_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                             U32 cmdSeq,           //!< The command sequence number
                             const Components::DetumbleMode& mode) override;

  public:
    // ----------------------------------------------------------------------
    //  Public helper methods
    // ----------------------------------------------------------------------

    //! Configure and initialize magnetorquer coils from parameters
    void configure();

  private:
    // ----------------------------------------------------------------------
    //  Private helper methods
    // ----------------------------------------------------------------------

    //! Drive level for each coil, indexed by MagnetorquerCoil
    using DriveLevels = std::array<I8, MagnetorquerCoil::NUM_CONSTANTS>;

    //! Send a drive level to one coil. An unconnected coil counts as success.
    Fw::Success startCoil(MagnetorquerCoil::T coil, I8 drive_level);

    //! Stop one coil. An unconnected coil counts as success.
    Fw::Success stopCoil(MagnetorquerCoil::T coil);

    //! Send each coil its drive level and record which coils may be energized
    void startMagnetorquers(const DriveLevels& drive_levels);

    //! Stop every coil that may be energized. A coil whose stop fails stays marked and is retried on the next call.
    void stopMagnetorquers();

    //! True while any coil may still be driving
    bool anyCoilEnergized() const;

    //! Stop the coils and return to the start of a fresh detumble cycle
    void resetCycle();

    //! Parameter update handler
    void parameterUpdated(FwPrmIdType id  //!< The parameter ID
                          ) override;

    //! Parameter load hook (fpp >= 3.4): the generated default forwards every parameter loaded at
    //! startup to parameterUpdated, which would announce all parameters on boot. Load is silent.
    void parameterLoaded(FwPrmIdType id,       //!< The parameter ID
                         Fw::ParamValid valid  //!< The parameter validity status
                         ) override;

    //! Actions to perform in the COOLDOWN state
    void stateCooldownActions();

    //! Actions to perform when entering the COOLDOWN state
    void stateEnterCooldownActions();

    //! Actions to perform when exiting the COOLDOWN state
    void stateExitCooldownActions();

    //! Actions to perform in the SENSING_ANGULAR_VELOCITY state
    void stateSensingAngularVelocityActions();

    //! Actions to perform when entering the SENSING_ANGULAR_VELOCITY state
    void stateEnterSensingAngularVelocityActions();

    //! Actions to perform when exiting the SENSING_ANGULAR_VELOCITY state
    void stateExitSensingAngularVelocityActions(F64 angular_velocity_magnitude_deg_sec);

    //! Actions to perform in the SENSING_MAGNETIC_FIELD state
    void stateSensingMagneticFieldActions();

    //! Start a torque pulse with the given drive levels and enter the given actuating state
    void beginTorque(const DriveLevels& drive_levels, DetumbleState::T actuating_state);

    //! Actions to perform in the ACTUATING_BDOT and ACTUATING_HYSTERESIS states: end the pulse after TORQUE_DURATION
    void stateActuatingActions();

  private:
    // ----------------------------------------------------------------------
    //  Private member variables
    // ----------------------------------------------------------------------

    BDot m_bdot;                           //!< B-Dot detumble algorithm class
    StrategySelector m_strategy_selector;  //!< Detumble helper class
    Magnetorquer m_x_plus_magnetorquer;    //!< X+ Coil parameters
    Magnetorquer m_x_minus_magnetorquer;   //!< X- Coil parameters
    Magnetorquer m_y_plus_magnetorquer;    //!< Y+ Coil parameters
    Magnetorquer m_y_minus_magnetorquer;   //!< Y- Coil parameters
    Magnetorquer m_z_minus_magnetorquer;   //!< Z- Coil parameters

    DetumbleMode m_mode = DetumbleMode::DISABLED;          //!< Detumble mode
    DetumbleState m_state = DetumbleState::COOLDOWN;       //!< Detumble state
    DetumbleStrategy m_strategy = DetumbleStrategy::IDLE;  //!< Detumble strategy

    Fw::Time m_cooldown_start_time = Fw::ZERO_TIME;  //!< Cooldown start time
    Fw::Time m_torque_start_time = Fw::ZERO_TIME;    //!< Torque start time

    std::array<bool, MagnetorquerCoil::NUM_CONSTANTS> m_coil_energized{};     //!< Coils that may be driving
    std::array<bool, MagnetorquerCoil::NUM_CONSTANTS> m_coil_stop_failing{};  //!< Coils whose last stop failed

    Fw::Time last_cycle_time = Fw::ZERO_TIME;  //!< Time of last run cycle
};

}  // namespace Components

#endif
