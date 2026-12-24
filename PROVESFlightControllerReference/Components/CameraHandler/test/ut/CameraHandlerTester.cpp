// ======================================================================
// \title  CameraHandlerTester.cpp
// \brief  cpp file for CameraHandler component test harness implementation class
// ======================================================================

#include "CameraHandlerTester.hpp"

#include <cstdio>

#include "Os/File.hpp"
#include "Os/FileSystem.hpp"
#include "Os/Task.hpp"

namespace Components {

namespace {

const char kImageEnd[] = "<IMG_END>";

}  // namespace

CameraHandlerTester ::CameraHandlerTester()
    : CameraHandlerGTestBase("CameraHandlerTester", CameraHandlerTester::MAX_HISTORY_SIZE), component("CameraHandler") {
    this->initComponents();
    this->connectPorts();
    removeFiles();
    // Short enough to keep the tests fast, long enough for the steady test's gaps on a loaded host
    this->component.m_stallTimeoutMs = STALL_TIMEOUT_MS;
}

CameraHandlerTester ::~CameraHandlerTester() {
    this->component.deinit();
    removeFiles();
}

// ----------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------

void CameraHandlerTester ::testImageClosesOnCompletingChunk() {
    const std::string first = image(100, 'a');
    this->feed(header(100));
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

void CameraHandlerTester ::testCorruptHeaderResyncs() {
    std::string bad = header(10);
    bad[CameraHandler::SIZE_TAG_OFFSET] = 'X';
    const std::string data = image(10, 'z');

    this->feed(bad + header(10) + data);

    ASSERT_EVENTS_InvalidImageHeader_SIZE(1);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(1);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testOversizedHeaderIsRejected() {
    this->feed(header(0x7FFFFFFF));
    this->feed(header(0));

    ASSERT_EVENTS_InvalidImageHeader_SIZE(2);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(0);

    // The parser is not stuck on them
    const std::string data = image(5, 'm');
    this->feed(header(5) + data);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
}

void CameraHandlerTester ::testStalledTransferClosesAndNextImageStarts() {
    const std::string partial = image(30, 'p');
    this->feed(header(100));
    this->feed(partial);

    // The camera gives up; after the timeout it sends the next image
    this->waitMs(STALL_TIMEOUT_MS + 100);
    const std::string next = image(50, 'n');
    this->feed(header(50) + next + kImageEnd);

    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_EVENTS_ImageTransferStalled(0, readImageName(1).c_str(), 30, 100);
    ASSERT_EQ(readImage(1), partial);
    ASSERT_EVENTS_ImageTransferStarted_SIZE(2);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(2), next);
}

void CameraHandlerTester ::testPingAfterStallIsSent() {
    this->feed(header(100));
    this->sendCmd_PING(0, 1);
    ASSERT_EVENTS_FailedCommandCurrentlyReceiving_SIZE(1);
    ASSERT_from_commandOut_SIZE(0);

    this->waitMs(STALL_TIMEOUT_MS + 100);
    this->sendCmd_PING(0, 2);

    ASSERT_EVENTS_ImageTransferStalled_SIZE(1);
    ASSERT_from_commandOut_SIZE(1);
    ASSERT_CMD_RESPONSE(0, CameraHandlerComponentBase::OPCODE_PING, 2, Fw::CmdResponse(Fw::CmdResponse::OK));
}

void CameraHandlerTester ::testSteadyTransferDoesNotStall() {
    const std::string data = image(200, 's');
    this->feed(header(200));
    for (U32 offset = 0; offset < data.size(); offset += 20) {
        this->waitMs(STALL_TIMEOUT_MS / 10);
        this->feed(data.substr(offset, 20));
    }

    ASSERT_EVENTS_ImageTransferStalled_SIZE(0);
    ASSERT_EVENTS_ImageTransferComplete_SIZE(1);
    ASSERT_EQ(readImage(1), data);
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

// ----------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------

void CameraHandlerTester ::feed(const std::string& bytes) {
    Fw::Buffer buffer(reinterpret_cast<U8*>(const_cast<char*>(bytes.data())), bytes.size());
    this->invoke_to_dataIn(0, buffer, Drv::ByteStreamStatus::OP_OK);
}

void CameraHandlerTester ::waitMs(U32 milliseconds) {
    Os::Task::delay(Fw::TimeInterval(milliseconds / 1000, (milliseconds % 1000) * 1000));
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
    U8 data[1024];
    FwSizeType size = sizeof(data);
    const Os::File::Status status = file.read(data, size);
    file.close();
    if (status != Os::File::OP_OK) {
        return "<unreadable " + path + ">";
    }
    return std::string(reinterpret_cast<const char*>(data), size);
}

void CameraHandlerTester ::removeFiles() {
    (void)Os::FileSystem::removeFile(CameraHandler::IMAGE_COUNT_PATH);
    for (U32 imageNumber = 1; imageNumber <= 3; imageNumber++) {
        (void)Os::FileSystem::removeFile(readImageName(imageNumber).c_str());
    }
}

}  // namespace Components
