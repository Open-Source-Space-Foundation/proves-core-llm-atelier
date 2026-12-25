// ======================================================================
// \title  CameraHandlerTester.hpp
// \brief  hpp file for CameraHandler component test harness implementation class
// ======================================================================

#ifndef Components_CameraHandlerTester_HPP
#define Components_CameraHandlerTester_HPP

#include <string>

#include "PROVESFlightControllerReference/Components/CameraHandler/CameraHandler.hpp"
#include "PROVESFlightControllerReference/Components/CameraHandler/CameraHandlerGTestBase.hpp"

namespace Components {

class CameraHandlerTester final : public CameraHandlerGTestBase {
  public:
    static const FwSizeType MAX_HISTORY_SIZE = 100;
    static const FwEnumStoreType TEST_INSTANCE_ID = 0;

    explicit CameraHandlerTester(bool useFakeClock = true);
    ~CameraHandlerTester();

    //! An image closes on the chunk that completes it, even when <IMG_END> shares that chunk
    void testImageClosesOnCompletingChunk();

    //! A header that shares a chunk with the end of the previous image starts the next image
    void testHeaderAfterImageEndStartsNextImage();

    //! A header split one byte per chunk is still found
    void testHeaderSplitAcrossChunks();

    //! A chunk larger than the protocol buffer with the header near its end loses no bytes
    void testLargeChunkWithHeaderInTail();

    //! A header token straddling the protocol buffer boundary (offset 128) is not lost
    void testTokenStraddlingProtocolBufferBoundary();

    //! A PONG is consumed once: later bytes do not match it again
    void testPongIsConsumed();

    //! Unsolicited PONG logs BadPongReceived and a PONG split across chunks is still recognized
    void testBadPongAndSplitPong();

    //! A truncated <IMG_START> or bad partial </SIZE> does not trap a subsequent PONG
    void testPartialHeaderDoesNotTrapPong();

    //! A header with bad opening or closing tags is skipped and logs size 0, then resyncs
    void testCorruptHeaderResyncs();

    //! A header announcing 0 or > MAX_IMAGE_SIZE is rejected, while exact MAX_IMAGE_SIZE is accepted
    void testHeaderSizeBounds();

    //! A transfer that stops receiving is closed, and the next header starts a new image
    void testStalledTransferClosesAndNextImageStarts();

    //! Exact STALL_TIMEOUT_MS boundary: 4999 ms stays open, 5000 ms stalls
    void testStallTimeoutExactBoundary();

    //! A PING during a transfer returns EXECUTION_ERROR; after a stall it closes the transfer and sends
    void testPingAfterStallIsSent();

    //! A slow but steady transfer is not mistaken for a stall
    void testSteadyTransferDoesNotStall();

    //! Header-only chunk emits BytesReceived once, and 0-byte OP_OK buffers do not refresh the stall timer
    void testZeroByteChunksDoNotDuplicateTlmOrRefreshStall();

    //! Setting the spacecraft clock during a transfer does not end it (uses default RawTimeClock)
    void testClockChangeDoesNotEndTransfer();

    //! TAKE_IMAGE during a transfer fails and sends nothing to the camera
    void testTakeImageDuringTransferIsRejected();

    //! SEND_COMMAND during a transfer is still forwarded without disturbing the active transfer
    void testSendCommandDuringTransfer();

    //! Non-OP_OK status on dataIn aborts an active transfer and records a file error
    void testBadByteStreamStatusAbortsTransfer();

    //! File open failure in beginTransfer logs an error, drops trailing chunk bytes, and recovers
    void testFileOpenFailureRecovers();

  private:
    class FakeClock final : public CameraHandler::StallClock {
      public:
        void advanceMs(U64 deltaMs) { m_nowMs += deltaMs; }
        bool markNow() override {
            m_markMs = m_nowMs;
            return true;
        }
        bool elapsed(Fw::TimeInterval& out) const override {
            const U64 diffMs = (m_nowMs >= m_markMs) ? (m_nowMs - m_markMs) : 0;
            out.set(static_cast<U32>(diffMs / 1000), static_cast<U32>((diffMs % 1000) * 1000));
            return true;
        }

      private:
        U64 m_nowMs = 0;
        U64 m_markMs = 0;
    };

    void connectPorts();
    void initComponents();

    //! Pass bytes to dataIn as PayloadCom would
    void feed(const std::string& bytes, Drv::ByteStreamStatus status = Drv::ByteStreamStatus::OP_OK);

    //! Advance the deterministic fake clock
    void advanceMs(U64 milliseconds);

    //! The image header for an image of the given size
    static std::string header(U32 imageSize);

    //! Image bytes of the given size that contain no protocol tokens
    static std::string image(U32 size, char seed);

    //! Path of an image file the component saved
    static std::string readImageName(U32 imageNumber);

    //! Contents of an image file the component saved
    static std::string readImage(U32 imageNumber);

    static void removeFiles();

    FakeClock m_clock;
    CameraHandler component;
};

}  // namespace Components

#endif
