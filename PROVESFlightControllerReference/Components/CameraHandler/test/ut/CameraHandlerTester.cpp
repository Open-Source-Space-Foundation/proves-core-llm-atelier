// ======================================================================
// \title  CameraHandlerTester.cpp
// \brief  cpp file for CameraHandler component test harness implementation class
// ======================================================================

#include "CameraHandlerTester.hpp"

#include <cstdio>

#include "Os/File.hpp"
#include "Os/FileSystem.hpp"

namespace Components {

namespace {

const char kImageEnd[] = "<IMG_END>";

}  // namespace

CameraHandlerTester ::CameraHandlerTester(bool useFakeClock)
    : CameraHandlerGTestBase("CameraHandlerTester", CameraHandlerTester::MAX_HISTORY_SIZE),
      component("CameraHandler", useFakeClock ? &this->m_clock : nullptr) {
    this->initComponents();
    this->connectPorts();
    removeFiles();
}

CameraHandlerTester ::~CameraHandlerTester() {
    this->component.deinit();
    removeFiles();
}

// ----------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------

void CameraHandlerTester ::testImageClosesOnCompletingChunk() {
    // Use >1024 B so readImage() is exercised past a single read buffer
    const std::string first = image(2048, 'a');
    this->feed(header(2048));
    this->feed(first + kImageEnd);

    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), first);
    ASSERT_TLM_IsReceiving(this->tlmHistory_IsReceiving->size() - 1, false);
}

void CameraHandlerTester ::testHeaderAfterImageEndStartsNextImage() {
    const std::string first = image(40, 'a');
    const std::string second = image(30, 'k');
    this->feed(header(40) + first + kImageEnd + header(30) + second + kImageEnd);

    ASSERT_EVENTS_ImageTransferStarted_SIZE(2);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(2);
    ASSERT_EQ(readImage(1), first);
    ASSERT_EQ(readImage(2), second);
}

void CameraHandlerTester ::testHeaderSplitAcrossChunks() {
    const std::string bytes = "noise\n" + header(20);
    for (const char c : bytes) {
        this->feed(std::string(1, c));
    }
    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferStarted(0, 20);

    const std::string data = image(20, 'q');
    this->feed(data);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testLargeChunkWithHeaderInTail() {
    // 256 bytes, the UART driver's largest chunk: text, then a header and image bytes past offset 128
    const std::string data = image(64, 'c');
    const std::string text(256 - 28 - 64, '.');
    const std::string chunk = text + header(64) + data;
    ASSERT_EQ(chunk.size(), 256U);

    this->feed(chunk);

    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testTokenStraddlingProtocolBufferBoundary() {
    // Place <IMG_START> starting at offset PROTOCOL_BUFFER_SIZE - 5 so it straddles the 128-byte slice boundary
    const U32 prefixLen = CameraHandler::PROTOCOL_BUFFER_SIZE - 5;
    const std::string data = image(32, 'b');
    const std::string chunk = std::string(prefixLen, '.') + header(32) + data;

    this->feed(chunk);

    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testPongIsConsumed() {
    this->sendCmd_PING(0, 1);
    ASSERT_from_commandOut_SIZE(1);

    this->feed("PONG\n");
    ASSERT_EVENTS_PongReceived_SIZE(1);

    // Bytes after the PONG must not match it again
    this->feed("ok\n");
    this->feed("x");
    ASSERT_EVENTS_PongReceived_SIZE(1);
    ASSERT_EVENTS_BadPongReceived_SIZE(0);

    // A second PING is answered only by a second PONG
    this->sendCmd_PING(0, 2);
    this->feed("noise\n");
    ASSERT_EVENTS_PongReceived_SIZE(1);
    this->feed("PONG\n");
    ASSERT_EVENTS_PongReceived_SIZE(2);
}

void CameraHandlerTester ::testBadPongAndSplitPong() {
    // Unsolicited PONG without a pending PING
    this->feed("PONG\n");
    ASSERT_EVENTS_PongReceived_SIZE(0);
    ASSERT_EVENTS_BadPongReceived_SIZE(1);

    // PONG split across two chunks after PING
    this->sendCmd_PING(0, 1);
    this->feed("PO");
    ASSERT_EVENTS_PongReceived_SIZE(0);
    this->feed("NG\n");
    ASSERT_EVENTS_PongReceived_SIZE(1);
    ASSERT_EVENTS_BadPongReceived_SIZE(1);
}

void CameraHandlerTester ::testPartialHeaderDoesNotTrapPong() {
    // Truncated <IMG_START> followed immediately by a PONG (16 bytes total < 28)
    this->sendCmd_PING(0, 1);
    this->feed("<IMG_START>");
    this->feed("PONG\n");

    ASSERT_EVENTS_InvalidImageHeader_SIZE(1);
    ASSERT_EVENTS_InvalidImageHeader(0, 0);
    ASSERT_EVENTS_PongReceived_SIZE(1);
    ASSERT_EVENTS_BadPongReceived_SIZE(0);

    // Truncated </SIZE> mismatch (< 28 bytes) followed by a PONG
    this->sendCmd_PING(0, 2);
    std::string badClose = header(10).substr(0, 24);  // "<IMG_START><SIZE><4B></S"
    badClose[23] = 'X';
    this->feed(badClose);
    this->feed("PONG\n");

    ASSERT_EVENTS_InvalidImageHeader_SIZE(2);
    ASSERT_EVENTS_InvalidImageHeader(1, 0);
    ASSERT_EVENTS_PongReceived_SIZE(2);
    ASSERT_EVENTS_BadPongReceived_SIZE(0);
}

void CameraHandlerTester ::testCorruptHeaderResyncs() {
    std::string badOpen = header(10);
    badOpen[badOpen.find("<SIZE>")] = 'X';

    std::string badClose = header(10);
    badClose[badClose.find("</SIZE>")] = 'X';

    const std::string data = image(10, 'z');
    this->feed(badOpen + badClose + header(10) + data);

    ASSERT_EVENTS_InvalidImageHeader_SIZE(2);
    ASSERT_EVENTS_InvalidImageHeader(0, 0);
    ASSERT_EVENTS_InvalidImageHeader(1, 0);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testHeaderSizeBounds() {
    this->feed(header(0));
    this->feed(header(CameraHandler::MAX_IMAGE_SIZE + 1));

    ASSERT_EVENTS_InvalidImageHeader_SIZE(2);
    ASSERT_EVENTS_InvalidImageHeader(0, 0);
    ASSERT_EVENTS_InvalidImageHeader(1, CameraHandler::MAX_IMAGE_SIZE + 1);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(0);

    // Exact MAX_IMAGE_SIZE is accepted; expire via stall so we do not write 1 MiB to disk
    this->feed(header(CameraHandler::MAX_IMAGE_SIZE));
    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferStarted(0, CameraHandler::MAX_IMAGE_SIZE);

    this->advanceMs(CameraHandler::STALL_TIMEOUT_MS);
    const std::string data = image(5, 'm');
    this->feed(header(5) + data);
    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(2), data);
}

void CameraHandlerTester ::testStalledTransferClosesAndNextImageStarts() {
    const std::string partial = image(30, 'p');
    this->feed(header(100));
    this->feed(partial);

    // The camera gives up; after the timeout it sends the next image
    this->advanceMs(CameraHandler::STALL_TIMEOUT_MS);
    const std::string next = image(50, 'n');
    this->feed(header(50) + next + kImageEnd);

    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_EVENTS_ImageTransferStalled(0, readImageName(1).c_str(), 30, 100);
    ASSERT_EQ(readImage(1), partial);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(2);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(2), next);
}

void CameraHandlerTester ::testStallTimeoutExactBoundary() {
    const std::string partial = image(10, 'e');
    this->feed(header(100));
    this->feed(partial);

    // 1 ms before STALL_TIMEOUT_MS: transfer must still be active
    this->advanceMs(CameraHandler::STALL_TIMEOUT_MS - 1);
    this->sendCmd_TAKE_IMAGE(0, 1);
    ASSERT_EVENTS_ImageTransferStalled_SIZE(0);
    ASSERT_EVENTS_FailedCommandCurrentlyReceiving_SIZE(1);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, CameraHandlerComponentBase::OPCODE_TAKE_IMAGE, 1,
                        Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));

    // At exactly STALL_TIMEOUT_MS: transfer expires and TAKE_IMAGE proceeds
    this->advanceMs(1);
    this->sendCmd_TAKE_IMAGE(0, 2);
    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_from_commandOut_SIZE(1);
    ASSERT_CMD_RESPONSE_SIZE(2);
    ASSERT_CMD_RESPONSE(1, CameraHandlerComponentBase::OPCODE_TAKE_IMAGE, 2, Fw::CmdResponse(Fw::CmdResponse::OK));
}

void CameraHandlerTester ::testPingAfterStallIsSent() {
    this->feed(header(100));
    this->sendCmd_PING(0, 1);
    ASSERT_EVENTS_FailedCommandCurrentlyReceiving_SIZE(1);
    ASSERT_from_commandOut_SIZE(0);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, CameraHandlerComponentBase::OPCODE_PING, 1,
                        Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));

    this->advanceMs(CameraHandler::STALL_TIMEOUT_MS);
    this->sendCmd_PING(0, 2);

    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_from_commandOut_SIZE(1);
    ASSERT_CMD_RESPONSE_SIZE(2);
    ASSERT_CMD_RESPONSE(1, CameraHandlerComponentBase::OPCODE_PING, 2, Fw::CmdResponse(Fw::CmdResponse::OK));
}

void CameraHandlerTester ::testSteadyTransferDoesNotStall() {
    const std::string data = image(200, 's');
    this->feed(header(200));
    for (U32 offset = 0; offset < data.size(); offset += 20) {
        this->advanceMs(CameraHandler::STALL_TIMEOUT_MS - 1);
        this->feed(data.substr(offset, 20));
    }

    ASSERT_EVENTS_ImageTransferStalled_SIZE(0);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testZeroByteChunksDoNotDuplicateTlmOrRefreshStall() {
    // Header-only chunk must emit BytesReceived(0) only once (from beginTransfer), not twice
    this->feed(header(100));
    ASSERT_TLM_BytesReceived_SIZE(1);
    ASSERT_TLM_BytesReceived(0, 0);

    // An empty OP_OK buffer mid-transfer must not reset the stall timer
    this->advanceMs(CameraHandler::STALL_TIMEOUT_MS - 1000);
    this->feed("");
    this->advanceMs(1000);

    this->sendCmd_PING(0, 1);
    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, CameraHandlerComponentBase::OPCODE_PING, 1, Fw::CmdResponse(Fw::CmdResponse::OK));
}

void CameraHandlerTester ::testClockChangeDoesNotEndTransfer() {
    const std::string data = image(60, 't');
    this->setTestTime(Fw::Time(TimeBase::TB_PROC_TIME, 100, 0));
    this->feed(header(60));
    this->feed(data.substr(0, 30));

    // The RTC is disciplined, or the ground sets the time, part way through the image
    this->setTestTime(Fw::Time(TimeBase::TB_SC_TIME, 1700000000, 0));
    this->feed(data.substr(30));

    ASSERT_EVENTS_ImageTransferStalled_SIZE(0);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testTakeImageDuringTransferIsRejected() {
    this->feed(header(10));
    this->sendCmd_TAKE_IMAGE(0, 7);

    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, CameraHandlerComponentBase::OPCODE_TAKE_IMAGE, 7,
                        Fw::CmdResponse(Fw::CmdResponse::EXECUTION_ERROR));
    ASSERT_EVENTS_FailedCommandCurrentlyReceiving_SIZE(1);
    ASSERT_from_commandOut_SIZE(0);

    // The transfer in progress still completes
    const std::string data = image(10, 'r');
    this->feed(data);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testSendCommandDuringTransfer() {
    this->feed(header(10));
    this->sendCmd_SEND_COMMAND(0, 3, Fw::CmdStringArg("status"));

    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, CameraHandlerComponentBase::OPCODE_SEND_COMMAND, 3, Fw::CmdResponse(Fw::CmdResponse::OK));
    ASSERT_from_commandOut_SIZE(1);

    const std::string data = image(10, 'd');
    this->feed(data);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testBadByteStreamStatusAbortsTransfer() {
    // Non-OP_OK while IDLE is ignored without recording an error
    this->feed("", Drv::ByteStreamStatus::OTHER_ERROR);
    ASSERT_EVENTS_CommandError_SIZE(0);
    ASSERT_TLM_FileErrorCount_SIZE(0);

    // Non-OP_OK while RECEIVING aborts the transfer and closes the file
    this->feed(header(50) + image(10, 'f'));
    this->feed("", Drv::ByteStreamStatus::OTHER_ERROR);

    ASSERT_EVENTS_CommandError_SIZE(1);
    ASSERT_TLM_FileErrorCount_SIZE(1);
    ASSERT_TLM_FileErrorCount(0, 1);
    ASSERT_TLM_IsReceiving(this->tlmHistory_IsReceiving->size() - 1, false);
    ASSERT_TLM_FileOpen(this->tlmHistory_FileOpen->size() - 1, false);

    // Subsequent transfer succeeds cleanly
    const std::string next = image(15, 'g');
    this->feed(header(15) + next);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(2), next);
}

void CameraHandlerTester ::testFileOpenFailureRecovers() {
    // Block the first image path with a directory so Os::File::open(OPEN_WRITE) fails
    const std::string blockedPath = readImageName(1);
    ASSERT_EQ(Os::FileSystem::createDirectory(blockedPath.c_str()), Os::FileSystem::OP_OK);

    // Trailing bytes in the same chunk (including a fake PONG) must be dropped, not parsed as protocol
    this->feed(header(20) + "PONG\n" + image(15, 'x'));

    ASSERT_EVENTS_CommandError_SIZE(1);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(0);
    ASSERT_EVENTS_BadPongReceived_SIZE(0);

    // Remove the blocking directory; the next image uses counter 2 and succeeds
    ASSERT_EQ(Os::FileSystem::removeDirectory(blockedPath.c_str()), Os::FileSystem::OP_OK);
    const std::string data = image(20, 'v');
    this->feed(header(20) + data);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(2), data);
}

// ----------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------

void CameraHandlerTester ::feed(const std::string& bytes, Drv::ByteStreamStatus status) {
    Fw::Buffer buffer(reinterpret_cast<U8*>(const_cast<char*>(bytes.data())), bytes.size());
    this->invoke_to_dataIn(0, buffer, status);
}

void CameraHandlerTester ::advanceMs(U64 milliseconds) {
    this->m_clock.advanceMs(milliseconds);
}

std::string CameraHandlerTester ::header(U32 imageSize) {
    std::string bytes = "<IMG_START><SIZE>";
    for (U32 shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<char>((imageSize >> shift) & 0xFF));
    }
    return bytes + "</SIZE>";
}

std::string CameraHandlerTester ::image(U32 size, char seed) {
    std::string bytes;
    bytes.reserve(size);
    for (U32 i = 0; i < size; i++) {
        bytes.push_back(static_cast<char>(seed + (i % 7)));
    }
    return bytes;
}

std::string CameraHandlerTester ::readImageName(U32 imageNumber) {
    char path[64];
    (void)snprintf(path, sizeof(path), CameraHandler::IMAGE_PATH_FORMAT, 0, imageNumber);
    return path;
}

std::string CameraHandlerTester ::readImage(U32 imageNumber) {
    const std::string path = readImageName(imageNumber);
    Os::File file;
    if (file.open(path.c_str(), Os::File::OPEN_READ) != Os::File::OP_OK) {
        return "<missing " + path + ">";
    }
    std::string result;
    U8 chunk[1024];
    while (true) {
        FwSizeType size = sizeof(chunk);
        const Os::File::Status status = file.read(chunk, size);
        if (status != Os::File::OP_OK) {
            file.close();
            return "<unreadable " + path + ">";
        }
        if (size == 0) {
            break;
        }
        result.append(reinterpret_cast<const char*>(chunk), static_cast<std::size_t>(size));
    }
    file.close();
    return result;
}

void CameraHandlerTester ::removeFiles() {
    U32 maxImage = 10;
    {
        Os::File countFile;
        U8 buffer[sizeof(U32)];
        FwSizeType size = sizeof(buffer);
        if (countFile.open(CameraHandler::IMAGE_COUNT_PATH, Os::File::OPEN_READ) == Os::File::OP_OK) {
            if (countFile.read(buffer, size) == Os::File::OP_OK && size == sizeof(buffer)) {
                Fw::ExternalSerializeBuffer deserializer(buffer, sizeof(buffer));
                deserializer.setBuffLen(size);
                U32 count = 0;
                if (deserializer.deserializeTo(count) == Fw::SerializeStatus::FW_SERIALIZE_OK && count > maxImage) {
                    maxImage = count;
                }
            }
            countFile.close();
        }
    }
    (void)Os::FileSystem::removeFile(CameraHandler::IMAGE_COUNT_PATH);
    for (U32 imageNumber = 1; imageNumber <= maxImage; imageNumber++) {
        const std::string path = readImageName(imageNumber);
        (void)Os::FileSystem::removeFile(path.c_str());
        (void)Os::FileSystem::removeDirectory(path.c_str());
    }
}

}  // namespace Components
