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
    static const U32 STALL_TIMEOUT_MS = 200;

    CameraHandlerTester();
    ~CameraHandlerTester();

    //! An image closes on the chunk that completes it, even when <IMG_END> shares that chunk
    void testImageClosesOnCompletingChunk();

    //! A header that shares a chunk with the end of the previous image starts the next image
    void testHeaderAfterImageEndStartsNextImage();

    //! A header split one byte per chunk is still found
    void testHeaderSplitAcrossChunks();

    //! A chunk larger than the protocol buffer with the header near its end loses no bytes
    void testLargeChunkWithHeaderInTail();

    //! A PONG is consumed once: later bytes do not match it again
    void testPongIsConsumed();

    //! A header with bad tags is skipped and a valid header after it is used
    void testCorruptHeaderResyncs();

    //! A header announcing an impossible size starts no transfer
    void testOversizedHeaderIsRejected();

    //! A transfer that stops receiving is closed, and the next header starts a new image
    void testStalledTransferClosesAndNextImageStarts();

    //! A PING after a stall closes the stalled transfer and reaches the camera
    void testPingAfterStallIsSent();

    //! A slow but steady transfer is not mistaken for a stall
    void testSteadyTransferDoesNotStall();

    //! Setting the spacecraft clock during a transfer does not end it
    void testClockChangeDoesNotEndTransfer();

    //! TAKE_IMAGE during a transfer fails and sends nothing to the camera
    void testTakeImageDuringTransferIsRejected();

  private:
    void connectPorts();
    void initComponents();

    //! Pass bytes to dataIn as PayloadCom would
    void feed(const std::string& bytes);

    //! Let real time pass
    static void waitMs(U32 milliseconds);

    //! The image header for an image of the given size
    static std::string header(U32 imageSize);

    //! Image bytes of the given size that contain no protocol tokens
    static std::string image(U32 size, char seed);

    //! Path of an image file the component saved
    static std::string readImageName(U32 imageNumber);

    //! Contents of an image file the component saved
    static std::string readImage(U32 imageNumber);

    static void removeFiles();

    CameraHandler component;
};

}  // namespace Components

#endif
