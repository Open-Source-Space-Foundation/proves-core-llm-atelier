// ======================================================================
// \title  CameraHandlerTestMain.cpp
// \brief  cpp file for CameraHandler component test main function
// ======================================================================

#include "CameraHandlerTester.hpp"

TEST(Transfer, ImageClosesOnCompletingChunk) {
    Components::CameraHandlerTester tester;
    tester.testImageClosesOnCompletingChunk();
}

TEST(Transfer, HeaderAfterImageEndStartsNextImage) {
    Components::CameraHandlerTester tester;
    tester.testHeaderAfterImageEndStartsNextImage();
}

TEST(Parser, HeaderSplitAcrossChunks) {
    Components::CameraHandlerTester tester;
    tester.testHeaderSplitAcrossChunks();
}

TEST(Parser, LargeChunkWithHeaderInTail) {
    Components::CameraHandlerTester tester;
    tester.testLargeChunkWithHeaderInTail();
}

TEST(Parser, TokenStraddlingProtocolBufferBoundary) {
    Components::CameraHandlerTester tester;
    tester.testTokenStraddlingProtocolBufferBoundary();
}

TEST(Parser, PongIsConsumed) {
    Components::CameraHandlerTester tester;
    tester.testPongIsConsumed();
}

TEST(Parser, BadPongAndSplitPong) {
    Components::CameraHandlerTester tester;
    tester.testBadPongAndSplitPong();
}

TEST(Parser, PartialHeaderDoesNotTrapPong) {
    Components::CameraHandlerTester tester;
    tester.testPartialHeaderDoesNotTrapPong();
}

TEST(Parser, CorruptHeaderResyncs) {
    Components::CameraHandlerTester tester;
    tester.testCorruptHeaderResyncs();
}

TEST(Parser, HeaderSizeBounds) {
    Components::CameraHandlerTester tester;
    tester.testHeaderSizeBounds();
}

TEST(Stall, StalledTransferClosesAndNextImageStarts) {
    Components::CameraHandlerTester tester;
    tester.testStalledTransferClosesAndNextImageStarts();
}

TEST(Stall, StallTimeoutExactBoundary) {
    Components::CameraHandlerTester tester;
    tester.testStallTimeoutExactBoundary();
}

TEST(Stall, PingAfterStallIsSent) {
    Components::CameraHandlerTester tester;
    tester.testPingAfterStallIsSent();
}

TEST(Stall, SteadyTransferDoesNotStall) {
    Components::CameraHandlerTester tester;
    tester.testSteadyTransferDoesNotStall();
}

TEST(Stall, ZeroByteChunksDoNotDuplicateTlmOrRefreshStall) {
    Components::CameraHandlerTester tester;
    tester.testZeroByteChunksDoNotDuplicateTlmOrRefreshStall();
}

TEST(Stall, ClockChangeDoesNotEndTransfer) {
    Components::CameraHandlerTester tester(false);
    tester.testClockChangeDoesNotEndTransfer();
}

TEST(Commands, TakeImageDuringTransferIsRejected) {
    Components::CameraHandlerTester tester;
    tester.testTakeImageDuringTransferIsRejected();
}

TEST(Commands, SendCommandDuringTransfer) {
    Components::CameraHandlerTester tester;
    tester.testSendCommandDuringTransfer();
}

TEST(Errors, BadByteStreamStatusAbortsTransfer) {
    Components::CameraHandlerTester tester;
    tester.testBadByteStreamStatusAbortsTransfer();
}

TEST(Errors, FileOpenFailureRecovers) {
    Components::CameraHandlerTester tester;
    tester.testFileOpenFailureRecovers();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
