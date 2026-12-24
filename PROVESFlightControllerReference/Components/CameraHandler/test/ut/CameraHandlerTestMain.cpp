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

TEST(Parser, PongIsConsumed) {
    Components::CameraHandlerTester tester;
    tester.testPongIsConsumed();
}

TEST(Parser, CorruptHeaderResyncs) {
    Components::CameraHandlerTester tester;
    tester.testCorruptHeaderResyncs();
}

TEST(Parser, OversizedHeaderIsRejected) {
    Components::CameraHandlerTester tester;
    tester.testOversizedHeaderIsRejected();
}

TEST(Stall, StalledTransferClosesAndNextImageStarts) {
    Components::CameraHandlerTester tester;
    tester.testStalledTransferClosesAndNextImageStarts();
}

TEST(Stall, PingAfterStallIsSent) {
    Components::CameraHandlerTester tester;
    tester.testPingAfterStallIsSent();
}

TEST(Stall, SteadyTransferDoesNotStall) {
    Components::CameraHandlerTester tester;
    tester.testSteadyTransferDoesNotStall();
}

TEST(Stall, ClockChangeDoesNotEndTransfer) {
    Components::CameraHandlerTester tester;
    tester.testClockChangeDoesNotEndTransfer();
}

TEST(Commands, TakeImageDuringTransferIsRejected) {
    Components::CameraHandlerTester tester;
    tester.testTakeImageDuringTransferIsRejected();
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
