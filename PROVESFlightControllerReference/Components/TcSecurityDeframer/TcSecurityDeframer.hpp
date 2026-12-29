// ======================================================================
// \title  TcSecurityDeframer.hpp
// \brief  hpp file for TcSecurityDeframer component implementation class
// ======================================================================

#ifndef Components_TcSecurityDeframer
#define Components_TcSecurityDeframer

#include <FprimeExtras/Utilities/FileHelper/FileHelper.hpp>
#include <Fw/Types/String.hpp>
#include <Os/File.hpp>
#include <Os/Mutex.hpp>
#include <atomic>

#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/Authenticator.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/Parser.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/SequenceStore.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/TcSecurityDeframerComponentAc.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/Validator.hpp"

namespace Components {

class TcSecurityDeframer final : public TcSecurityDeframerComponentBase {
  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct TcSecurityDeframer object
    TcSecurityDeframer(const char* const compName  //!< The component name
    );

    //! Destroy TcSecurityDeframer object
    ~TcSecurityDeframer();

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for typed input ports
    // ----------------------------------------------------------------------

    //! Handler implementation for dataIn
    //!
    //! Receives [Security Header | Data Field | Security Trailer] from TcDeframer (which
    //! has already stripped the TC Primary Header and FECF), verifies the Security Header
    //! and MAC, records the result in the frame context authenticated flag, and forwards
    //! the Data Field per CCSDS 355.0-B-2 §3.3.3.3. Structurally invalid frames are
    //! returned upstream on dataReturnOut.
    void dataIn_handler(FwIndexType portNum,                 //!< The port number
                        Fw::Buffer& data,                    //!< The frame buffer
                        const ComCfg::FrameContext& context  //!< The frame context
                        ) override;

    //! Handler implementation for dataReturnIn
    //!
    //! Returns ownership of buffers sent on dataOut back to the upstream component
    void dataReturnIn_handler(FwIndexType portNum,                 //!< The port number
                              Fw::Buffer& data,                    //!< The frame buffer
                              const ComCfg::FrameContext& context  //!< The frame context
                              ) override;

    //! Handler implementation for run
    //!
    //! Rate-group tick (1 Hz in the reference deployment). Persists the in-memory sequence number to
    //! its slot files when it differs from the last value known to be on disk. Runs on the
    //! rate-group thread under m_persistLock only, never m_sequenceNumberLock, so the filesystem
    //! write cannot delay dataIn.
    void run_handler(FwIndexType portNum,  //!< The port number
                     U32 context           //!< The call order
                     ) override;

    //! Handler implementation for prepareForReboot
    //!
    //! Flushes the in-memory sequence number to its slot files before an intentional reboot, under
    //! m_persistLock so it cannot interleave with a run tick or SET_SEQ_NUM write.
    void prepareForReboot_handler(FwIndexType portNum  //!< The port number
                                  ) override;

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for commands
    // ----------------------------------------------------------------------

    //! Handler implementation for command GET_SEQ_NUM
    void GET_SEQ_NUM_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                U32 cmdSeq            //!< The command sequence number
                                ) override;

    //! Handler implementation for command SET_SEQ_NUM
    void SET_SEQ_NUM_cmdHandler(FwOpcodeType opCode,  //!< The opcode
                                U32 cmdSeq,           //!< The command sequence number
                                U32 seqNum            //!< The sequence number to set
                                ) override;

    // ----------------------------------------------------------------------
    // Parameter hooks
    // ----------------------------------------------------------------------

    //! Applies a PRM_SET of SEQ_NUM_WINDOW at once, so the operator sees its effect before PRM_SAVE
    void parameterUpdated(FwPrmIdType id  //!< The parameter ID
                          ) override;

    //! Silent: configure() reads the parameters after they are loaded at startup
    void parameterLoaded(FwPrmIdType id,       //!< The parameter ID
                         Fw::ParamValid valid  //!< The parameter validity status
                         ) override;

  public:
    // ----------------------------------------------------------------------
    // Public helper methods
    // ----------------------------------------------------------------------

    //! Initialize component
    //!
    //! Restores the sequence number from the slot files "<fileBase>.0" and "<fileBase>.1". Each instance
    //! needs its own fileBase: two counters persisting to one file can regress it.
    void configure(const char* fileBase  //!< Path prefix of this instance's slot files
    );

  private:
    // ----------------------------------------------------------------------
    // Private helper methods
    // ----------------------------------------------------------------------

    //! Result of checking a file path before reading it
    enum class PathStatus {
        Absent,  //!< Path definitely does not exist
        File,    //!< Path exists and is a regular file
        Error,   //!< Stat failed or path is not a regular file
    };

    //! Absent only on a definite DOESNT_EXIST, Error on any stat error or non-file, else File
    PathStatus presence(const char* path  //!< The file path
    );

    //! Reads one slot file
    SequenceStore::Slot readSlot(const Fw::StringBase& path  //!< The slot file path
    );

    //! Reads the pre-slot single-file record, used only before this board's first slot write
    SequenceStore::Slot readLegacy();

    //! Writes the value to m_writeSlot and, on success, moves m_writeSlot to the other slot, so the slot
    //! just written becomes the backup. A failed write leaves m_writeSlot in place: the other slot still
    //! holds the last value written successfully. Caller holds m_persistLock.
    Os::File::Status writeSequenceNumber(const U32 value  //!< The sequence number to write
    );

    //! Writes the value to both slots, m_writeSlot first; stops at the first failure. Caller holds m_persistLock.
    Os::File::Status writeBothSlots(const U32 value  //!< The sequence number to write
    );

    //! SEQ_NUM_WINDOW if it is in range, else the default with a SequenceNumberWindowInvalid event
    U32 windowFromParam();

    //! Persists the in-memory sequence number if it differs from the value known to be on disk.
    //! Takes m_persistLock only; never m_sequenceNumberLock.
    void persistIfChanged();

  private:
    // ----------------------------------------------------------------------
    // Private member variables
    // ----------------------------------------------------------------------

    // m_sequenceNumberLock serializes validate-and-advance in dataIn against SET_SEQ_NUM, GET_SEQ_NUM and
    // configure(). The counter itself is atomic so run_handler can read it without that lock, keeping
    // SD-card I/O off the frame-processing thread.
    Os::Mutex m_sequenceNumberLock;     //!< Mutex serializing sequence number validate-and-advance
    std::atomic<U32> m_sequenceNumber;  //!< The current (last accepted) sequence number
    U32 m_sequenceNumberWindow;         //!< The allowed window for sequence number validation

    // m_persistLock serializes the three filesystem writers (run_handler, prepareForReboot_handler and
    // SET_SEQ_NUM) and guards m_persistedSequenceNumber. dataIn never takes it. Lock order where both are
    // held: m_sequenceNumberLock then m_persistLock (SET_SEQ_NUM); the two signal handlers take
    // m_persistLock alone.
    Os::Mutex m_persistLock;        //!< Mutex serializing sequence number file I/O
    U32 m_persistedSequenceNumber;  //!< Last value written to disk; set to (value - 1) when the next tick must write
    bool m_persistBothSlots;        //!< True when both slots must be rewritten (e.g. after a partial SET_SEQ_NUM write)
    Fw::String m_slotPaths[SequenceStore::kSlotCount];  //!< This instance's slot files
    U8 m_writeSlot;                                     //!< Slot the next write goes to

    uint32_t m_hmacKeyId;  //!< The HMAC key ID used for authentication
};

}  // namespace Components

#endif  // Components_TcSecurityDeframer
