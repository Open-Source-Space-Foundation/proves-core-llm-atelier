// ======================================================================
// \title  ModeManager.hpp
// \author Auto-generated
// \brief  hpp file for ModeManager component implementation class
// ======================================================================

#ifndef Components_ModeManager_HPP
#define Components_ModeManager_HPP

#include <Os/File.hpp>
#include <Os/Mutex.hpp>
#include <atomic>

#include "Fw/Time/Time.hpp"
#include "Fw/Types/String.hpp"
#include "PROVESFlightControllerReference/Components/ModeManager/FppConstantsAc.hpp"
#include "PROVESFlightControllerReference/Components/ModeManager/ModeManagerComponentAc.hpp"

namespace Components {

class ModeManager : public ModeManagerComponentBase {
    //! Grant the unit-test harness access to STATE_FILE_PATH and the
    //! PersistentState layout for seeding/inspecting state files
    friend class ModeManagerTester;

  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct ModeManager object
    ModeManager(const char* const compName  //!< The component name
    );

    //! Destroy ModeManager object
    ~ModeManager();

    //! Restore persisted mode and bring the hardware in line with it
    //!
    //! Must be called from the topology after ports are connected and the GPIO
    //! drivers are open. This does real I/O -- it drives the load switches --
    //! so it cannot run from init(), which the topology calls before
    //! connectComponents() and configureTopology().
    void restorePersistentState();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for user-defined typed input ports
    // ----------------------------------------------------------------------

    //! Handler implementation for run
    //!
    //! Port receiving calls from the rate group (1Hz)
    void run_handler(FwIndexType portNum,  //!< The port number
                     U32 context           //!< The call order
                     ) override;

    //! Handler implementation for completeSequence
    //!
    //! Port receiving completion status from the safe mode sequence
    void completeSequence_handler(FwIndexType portNum,             //!< The port number
                                  FwOpcodeType opCode,             //!< The opcode (unused)
                                  U32 cmdSeq,                      //!< The command sequence number (unused)
                                  const Fw::CmdResponse& response  //!< The command response
                                  ) override;

    //! Handler implementation for forceSafeMode
    //!
    //! Port to force safe mode entry (callable by other components)
    //! @param reason The reason for entering safe mode (NONE defaults to EXTERNAL_REQUEST)
    void forceSafeMode_handler(FwIndexType portNum,                      //!< The port number
                               const Components::SafeModeReason& reason  //!< The safe mode reason
                               ) override;

    //! Handler implementation for getMode
    //!
    //! Port to query the current system mode
    Components::SystemMode getMode_handler(FwIndexType portNum  //!< The port number
                                           ) override;

    //! Handler implementation for prepareForReboot
    //!
    //! Port called before intentional reboot to set clean shutdown flag
    void prepareForReboot_handler(FwIndexType portNum  //!< The port number
                                  ) override;

    //! Handler implementation for packetRouted
    //!
    //! Resets the command loss timer when an authenticated packet is received
    void packetRouted_handler(FwIndexType portNum  //!< The port number
                              ) override;

    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    //! Handler implementation for command FORCE_SAFE_MODE
    void FORCE_SAFE_MODE_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                    U32 cmdSeq            //!< The command sequence number
                                    ) override;

    //! Handler implementation for command EXIT_SAFE_MODE
    void EXIT_SAFE_MODE_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                   U32 cmdSeq            //!< The command sequence number
                                   ) override;

    //! Handler implementation for command GET_CURRENT_MODE
    void GET_CURRENT_MODE_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                     U32 cmdSeq            //!< The command sequence number
                                     ) override;

    //! Handler implementation for command GET_SAFE_MODE_REASON
    void GET_SAFE_MODE_REASON_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                         U32 cmdSeq            //!< The command sequence number
                                         ) override;

  private:
    // ----------------------------------------------------------------------
    // Private helper methods
    // ----------------------------------------------------------------------

    //! Load persistent state from file
    void loadState();

    //! Save persistent state to file
    void saveState();

    //! Write persistent state to file, zero-initializing padding and preserving m_cleanShutdown
    void writeState(const char* openOp, const char* writeOp);

    //! Update m_batteryUnknownOverride, emit event and immediate telemetry, and optionally persist
    void setBatteryUnknownOverride(bool enabled, bool persist);

    //! Fall back to the default state (NORMAL, count 0, reason NONE) when persisted state is missing or unusable
    void useDefaultState();

    //! Whether a safe-mode entry dispatches the safe-mode command sequence
    enum class SafeModeSequence : U8 { RUN, SKIP };

    //! The only NORMAL -> SAFE_MODE transition. Asserts the mode is NORMAL: callers decide what an
    //! entry request in SAFE_MODE means (ignore, OK no-op, or keep the reason)
    void enterSafeMode(Components::SafeModeReason reason, SafeModeSequence sequence);

    //! The only SAFE_MODE -> NORMAL transition. Asserts the mode is SAFE_MODE
    void exitSafeMode();

    //! Send the current mode on every connected modeChanged port
    void broadcastMode();

    //! Turn off non-critical components
    void turnOffNonCriticalComponents();

    //! Turn on components (restore normal operation)
    void turnOnComponents();

    // run the safe mode seauence
    void runSafeModeSequence();

    //! Get current voltage from INA219 system power manager
    //! Queries voltage via the voltageGet output port
    //! \param valid Output parameter indicating if the voltage reading is valid
    //! \return Current voltage (only valid if valid parameter is set to true)
    F32 getCurrentVoltage(bool& valid);

    //! Check for command loss; on timeout enter safe mode (from NORMAL only) and stop the watchdog
    void commandLossCheck(U32 commLossSeconds);

    //! Mode thresholds as used at run time
    struct ModeParameters {
        F32 entryVoltage;     //!< SafeModeEntryVoltage (V)
        F32 recoveryVoltage;  //!< SafeModeRecoveryVoltage (V)
        U32 debounceSeconds;  //!< SafeModeDebounceSeconds
        U32 commLossSeconds;  //!< COMM_LOSS_TIME seconds
    };

    //! FPP defaults of the mode parameters (sourced from ModeManager.fpp constants)
    static ModeParameters defaultModeParameters();

    //! Read the mode parameters; a group that breaks its bounds is reported and replaced by its defaults
    ModeParameters getModeParameters();

    // ----------------------------------------------------------------------
    // Private enums and types
    // ----------------------------------------------------------------------

    //! System mode enumeration
    enum class SystemMode : U8 { SAFE_MODE = 1, NORMAL = 2 };

    //! Result of the most recent voltage read
    enum class VoltageReadStatus : U8 { NONE, VALID, FAILED };

    //! Persistent state structure
    struct PersistentState {
        U8 mode;                    //!< Current mode (SystemMode)
        U32 safeModeEntryCount;     //!< Number of times safe mode entered
        U8 safeModeReason;          //!< Reason for safe mode entry (SafeModeReason)
        U8 cleanShutdown;           //!< Clean shutdown flag (1 = clean, 0 = unclean)
        U8 batteryUnknownOverride;  //!< Ground override for failed battery reads (1 = override active, 0 = inactive)
    };
    // The override byte sits in what was tail padding, so state files written before it still load
    static_assert(sizeof(PersistentState) == 12, "PersistentState size must not change");

    // ----------------------------------------------------------------------
    // Private member variables
    // ----------------------------------------------------------------------

    std::atomic<SystemMode> m_mode;               //!< Current system mode (atomic for lock-free getMode_handler reads)
    U32 m_safeModeEntryCount;                     //!< Counter for safe mode entries
    Components::SafeModeReason m_safeModeReason;  //!< Current safe mode reason
    U32 m_safeModeVoltageCounter;                 //!< Counter for low voltage in NORMAL mode
    U32 m_recoveryVoltageCounter;                 //!< Counter for voltage recovery in SAFE_MODE

    Os::Mutex m_commandLossMutex;  //!< Protects command loss state against concurrent access
    U32 m_commandLossCounter;      //!< Value of runCounter when last command was received
    bool m_commandLossDebounce;    //!< Prevents re-triggering safe mode entry while command loss persists

    bool m_cleanShutdown;                 //!< Preserves cleanShutdown=1 across writes after prepareForReboot
    VoltageReadStatus m_lastVoltageRead;  //!< Result of the most recent voltage read (NONE before first tick)
    U32 m_voltageUnknownCounter;          //!< Consecutive NORMAL ticks whose voltage read failed
    bool m_batteryUnknownOverride;        //!< Ground override: failed reads do not enter BATTERY_UNKNOWN
    U32 m_voltageReadFailures;            //!< Ticks since boot whose voltage read failed (telemetered)

    // ----------------------------------------------------------------------
    // Constants
    // ----------------------------------------------------------------------

#ifdef BUILD_UT
    // Unit tests run on the host, where "/" may not be writable; a relative
    // path lands in the working directory. A compile-time switch rather than
    // a settable member keeps the flight binary unchanged.
    static constexpr const char* STATE_FILE_PATH = "ModeManagerTester_state.bin";  //!< State file path
#else
    static constexpr const char* STATE_FILE_PATH = "/mode_state.bin";  //!< State file path
#endif
};

}  // namespace Components

#endif
