// ======================================================================
// \title  CameraHandler.hpp
// \author moises
// \brief  hpp file for CameraHandler component implementation class
//         Handles camera protocol processing and image file saving
// ======================================================================

#ifndef Components_CameraHandler_HPP
#define Components_CameraHandler_HPP

#include <string>

#include "Os/File.hpp"
#include "Os/RawTime.hpp"
#include "PROVESFlightControllerReference/Components/CameraHandler/CameraHandlerComponentAc.hpp"

namespace Components {

class CameraHandler final : public CameraHandlerComponentBase {
    friend class CameraHandlerTester;

  public:
    //! Construct CameraHandler object
    CameraHandler(const char* const compName  //!< The component name
    );

    //! Destroy CameraHandler object
    ~CameraHandler();

    void configure(U32 cam_num) { this->cam_number = cam_num; }

    // Protocol: <IMG_START><SIZE>[4-byte little-endian uint32]</SIZE>[image data]<IMG_END>
    static constexpr U32 IMG_START_LEN = 11;      // strlen("<IMG_START>")
    static constexpr U32 SIZE_TAG_LEN = 6;        // strlen("<SIZE>")
    static constexpr U32 SIZE_VALUE_LEN = 4;      // little-endian uint32
    static constexpr U32 SIZE_CLOSE_TAG_LEN = 7;  // strlen("</SIZE>")
    static constexpr U32 PONG_LEN = 4;            // strlen("PONG")
    static constexpr U32 SIZE_TAG_OFFSET = IMG_START_LEN;
    static constexpr U32 SIZE_VALUE_OFFSET = SIZE_TAG_OFFSET + SIZE_TAG_LEN;
    static constexpr U32 SIZE_CLOSE_TAG_OFFSET = SIZE_VALUE_OFFSET + SIZE_VALUE_LEN;
    static constexpr U32 HEADER_SIZE = SIZE_CLOSE_TAG_OFFSET + SIZE_CLOSE_TAG_LEN;  // 28 bytes

    //! Bytes kept between chunks while looking for a token: enough for the longest token minus one
    static constexpr U32 TOKEN_TAIL = IMG_START_LEN - 1;
    static constexpr U32 PROTOCOL_BUFFER_SIZE = 128;
    static_assert(PROTOCOL_BUFFER_SIZE >= HEADER_SIZE, "protocol buffer must hold a whole header");

    //! Largest image the header may announce. A bigger (or zero) size is a corrupted header.
    static constexpr U32 MAX_IMAGE_SIZE = 1024 * 1024;

    //! A transfer that receives no bytes for this long is abandoned. The camera gives up after
    //! 2 s without an ACK, so a live transfer never pauses this long.
    static constexpr U32 STALL_TIMEOUT_MS = 5000;

  private:
    //! Receiver state. IDLE parses protocol tokens; RECEIVING streams image bytes into m_file.
    //! The file is open exactly when the state is RECEIVING.
    enum class RxState : U8 { IDLE, RECEIVING };

    //! Why a transfer ended
    enum class TransferEnd : U8 { COMPLETE, WRITE_FAILED, STALLED };

    // ----------------------------------------------------------------------
    // Handler implementations
    // ----------------------------------------------------------------------

    void dataIn_handler(FwIndexType portNum, Fw::Buffer& buffer, const Drv::ByteStreamStatus& status) override;

    //! Type in "snap" to capture an image
    void TAKE_IMAGE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) override;

    void SEND_COMMAND_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdStringArg& cmd) override;

    void PING_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) override;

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

    //! End a transfer that has received nothing for m_stallTimeoutMs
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
    U8 m_lastMilestone = 0;    // Last progress milestone emitted (0, 25, 50, 75)
    Os::RawTime m_lastRxTime;  // Monotonic time the current transfer last received bytes
    U32 m_stallTimeoutMs = STALL_TIMEOUT_MS;

    bool m_waiting_for_pong = false;
    U32 m_file_error_count = 0;
    U32 m_images_saved = 0;
    U32 cam_number = 0;  // Camera number for filename generation

    U8 m_protocolBuffer[PROTOCOL_BUFFER_SIZE];
    U32 m_protocolBufferSize = 0;

#ifdef BUILD_UT
    // Unit tests run on the host, where "/" may not be writable
    static constexpr const char* IMAGE_COUNT_PATH = "CameraHandlerTester_image_count.bin";
    static constexpr const char* IMAGE_PATH_FORMAT = "CameraHandlerTester_cam%03d_img_%03d.jpg";
#else
    static constexpr const char* IMAGE_COUNT_PATH = "/image_count.bin";
    static constexpr const char* IMAGE_PATH_FORMAT = "/cam%03d_img_%03d.jpg";
#endif
};

}  // namespace Components

#endif
