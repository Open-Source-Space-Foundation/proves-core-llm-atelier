// ======================================================================
// \title  CameraHandler.hpp
// \author moises
// \brief  hpp file for CameraHandler component implementation class
//         Handles camera protocol processing and image file saving
// ======================================================================

#ifndef Components_CameraHandler_HPP
#define Components_CameraHandler_HPP

#include <string>

#include "Fw/Time/TimeInterval.hpp"
#include "Os/File.hpp"
#include "Os/RawTime.hpp"
#include "PROVESFlightControllerReference/Components/CameraHandler/CameraHandlerComponentAc.hpp"

namespace Components {

class CameraHandler final : public CameraHandlerComponentBase {
  public:
    //! Monotonic clock seam for stall detection. Default uses Os::RawTime (monotonic uptime on Zephyr).
    struct StallClock {
        virtual ~StallClock() = default;
        //! Record the current timestamp; returns true on success
        virtual bool markNow() = 0;
        //! Compute elapsed time since the last markNow(); returns true on success
        virtual bool elapsed(Fw::TimeInterval& out) const = 0;
    };

    //! Construct CameraHandler object
    explicit CameraHandler(const char* const compName,  //!< The component name
                           StallClock* clock = nullptr  //!< Optional stall clock override (defaults to Os::RawTime)
    );

    //! Destroy CameraHandler object
    ~CameraHandler();

    void configure(U32 cam_num) { this->cam_number = cam_num; }

    static constexpr U32 PROTOCOL_BUFFER_SIZE = 128;

    //! Largest image the header may announce. A bigger (or zero) size is a corrupted header.
    static constexpr U32 MAX_IMAGE_SIZE = 1024 * 1024;

    //! A transfer that receives no bytes for this long is abandoned. The camera gives up after
    //! 2 s without an ACK, so a live transfer never pauses this long.
    static constexpr U32 STALL_TIMEOUT_MS = 5000;

#ifdef BUILD_UT
    // Unit tests run on the host, where "/" may not be writable
    static constexpr const char* IMAGE_COUNT_PATH = "CameraHandlerTester_image_count.bin";
    static constexpr const char* IMAGE_PATH_FORMAT = "CameraHandlerTester_cam%03d_img_%03d.jpg";
#else
    static constexpr const char* IMAGE_COUNT_PATH = "/image_count.bin";
    static constexpr const char* IMAGE_PATH_FORMAT = "/cam%03d_img_%03d.jpg";
#endif

  private:
    //! Receiver state. IDLE parses protocol tokens; RECEIVING streams image bytes into m_file.
    //! The file is open exactly when the state is RECEIVING.
    enum class RxState : U8 { IDLE, RECEIVING };

    //! Why a transfer ended
    enum class TransferEnd : U8 { COMPLETE, WRITE_FAILED, STALLED };

    class RawTimeClock final : public StallClock {
      public:
        bool markNow() override;
        bool elapsed(Fw::TimeInterval& out) const override;

      private:
        Os::RawTime m_mark;
    };

    // ----------------------------------------------------------------------
    // Handler implementations
    // ----------------------------------------------------------------------

    void dataIn_handler(FwIndexType portNum, Fw::Buffer& buffer, const Drv::ByteStreamStatus& status) override;

    //! Type in "snap" to capture an image
    void TAKE_IMAGE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) override;

    void SEND_COMMAND_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdStringArg& cmd) override;

    void PING_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) override;

    // ----------------------------------------------------------------------
    // Command helpers
    // ----------------------------------------------------------------------

    //! Reject a command with EXECUTION_ERROR if a transfer is currently active
    bool rejectIfReceiving(FwOpcodeType opCode, U32 cmdSeq);

    //! Forward a newline-terminated command to PayloadCom and respond OK
    void sendCommand(FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdStringArg& cmd);

    // ----------------------------------------------------------------------
    // Receiver
    // ----------------------------------------------------------------------

    //! Feed received bytes through the state machine
    void consume(const U8* data, U32 size);

    //! Parse the protocol buffer for PONG and image headers until it holds no complete token
    void parseProtocolBuffer();

    //! Drop the first count bytes of the protocol buffer
    void dropProtocolBytes(U32 count);

    //! Write up to the rest of the image from data; returns the bytes consumed
    U32 writeImageBytes(const U8* data, U32 size);

    //! Open the next image file and enter RECEIVING
    void beginTransfer(U32 imageSize);

    //! Close the file, report how the transfer ended and return to IDLE
    void endTransfer(TransferEnd how);

    //! End a transfer that has received nothing for STALL_TIMEOUT_MS
    void expireStalledTransfer();

    void emitTransferTlm();

    bool writeImageCount(U32 count);
    bool readImageCount(U32& count);

    // ----------------------------------------------------------------------
    // Member variables
    // ----------------------------------------------------------------------

    RxState m_state = RxState::IDLE;
    Os::File m_file;
    std::string m_currentFilename;
    U32 m_expected_size = 0;
    U32 m_bytes_received = 0;
    U8 m_lastMilestone = 0;  // Last progress milestone emitted (0, 25, 50, 75)
    RawTimeClock m_defaultClock;
    StallClock* m_clock;

    bool m_waiting_for_pong = false;
    U32 m_file_error_count = 0;
    U32 m_images_saved = 0;
    U32 cam_number = 0;  // Camera number for filename generation

    U8 m_protocolBuffer[PROTOCOL_BUFFER_SIZE];
    U32 m_protocolBufferSize = 0;
};

}  // namespace Components

#endif
