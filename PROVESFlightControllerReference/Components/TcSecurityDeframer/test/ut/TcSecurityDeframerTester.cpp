// ======================================================================
// \title  TcSecurityDeframerTester.cpp
// \brief  cpp file for TcSecurityDeframer component test harness implementation class
// ======================================================================

#include "TcSecurityDeframerTester.hpp"

#include <FprimeExtras/Utilities/FileHelper/FileHelper.hpp>
#include <Os/File.hpp>
#include <Os/FileSystem.hpp>

#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/FppConstantsAc.hpp"

namespace Components {

// ----------------------------------------------------------------------
// Construction and destruction
// ----------------------------------------------------------------------

TcSecurityDeframerTester ::TcSecurityDeframerTester()
    : TcSecurityDeframerGTestBase("TcSecurityDeframerTester", TcSecurityDeframerTester::MAX_HISTORY_SIZE),
      component("TcSecurityDeframer") {
    this->initComponents();
    this->connectPorts();
    this->cleanTestFiles();
}

TcSecurityDeframerTester ::~TcSecurityDeframerTester() {
    this->cleanTestFiles();
    this->component.deinit();
}

// ----------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------

void TcSecurityDeframerTester ::testSetSeqNumPartialSlotFailureHealsOnRun() {
    this->component.loadParameters();
    this->component.configure(TEST_SLOT_BASE);

    // Seed both slots with 100. Fresh configure writes slot 0 (m_writeSlot -> 1); SET_SEQ_NUM writes slot 1
    // then slot 0 (m_writeSlot -> 1 again).
    this->sendCmd_SET_SEQ_NUM(0, 1, 100);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, TcSecurityDeframerComponentBase::OPCODE_SET_SEQ_NUM, 1, Fw::CmdResponse::OK);
    this->clearHistory();

    // Block the second slot that writeBothSlots will write (slot 0) by replacing it with a directory.
    ASSERT_EQ(Os::FileSystem::removeFile(TEST_SLOT_0), Os::FileSystem::OP_OK);
    ASSERT_EQ(Os::FileSystem::createDirectory(TEST_SLOT_0), Os::FileSystem::OP_OK);

    // SET_SEQ_NUM(500000) writes 500000 into slot 1, then fails on slot 0 and returns EXECUTION_ERROR.
    this->sendCmd_SET_SEQ_NUM(0, 2, 500000);
    ASSERT_CMD_RESPONSE_SIZE(1);
    ASSERT_CMD_RESPONSE(0, TcSecurityDeframerComponentBase::OPCODE_SET_SEQ_NUM, 2, Fw::CmdResponse::EXECUTION_ERROR);
    ASSERT_EVENTS_SequenceNumberWriteFailed_SIZE(1);

    // Confirm we actually reproduced the partial-write state: slot 1 holds the rejected 500000 on disk.
    U32 slot1Value = 0;
    ASSERT_TRUE(this->readSlotValue(TEST_SLOT_1, slot1Value));
    ASSERT_EQ(slot1Value, 500000u);

    // Make slot 0 writable again and run one 1 Hz persistence tick.
    ASSERT_EQ(Os::FileSystem::removeDirectory(TEST_SLOT_0), Os::FileSystem::OP_OK);
    this->clearHistory();
    this->invoke_to_run(0, 0);

    // Both slots must now hold the unchanged counter (100), not {100, 500000}.
    U32 healedSlot0 = 0;
    U32 healedSlot1 = 0;
    ASSERT_TRUE(this->readSlotValue(TEST_SLOT_0, healedSlot0));
    ASSERT_TRUE(this->readSlotValue(TEST_SLOT_1, healedSlot1));
    ASSERT_EQ(healedSlot0, 100u);
    ASSERT_EQ(healedSlot1, 100u);

    // Simulated reboot: re-configure must restore 100 cleanly without jumping ahead or locking out ground.
    this->clearHistory();
    this->component.configure(TEST_SLOT_BASE);
    ASSERT_EVENTS_SequenceNumberRestoredAhead_SIZE(0);
    this->sendCmd_GET_SEQ_NUM(0, 3);
    ASSERT_EVENTS_SequenceNumberGet_SIZE(1);
    ASSERT_EVENTS_SequenceNumberGet(0, 100u);
}

void TcSecurityDeframerTester ::testSetSeqNumPartialSlotFailureHealsOnPrepareForReboot() {
    this->component.loadParameters();
    this->component.configure(TEST_SLOT_BASE);
    this->sendCmd_SET_SEQ_NUM(0, 1, 100);
    this->clearHistory();

    // Force partial write failure on slot 0 while slot 1 receives the rejected 500000.
    ASSERT_EQ(Os::FileSystem::removeFile(TEST_SLOT_0), Os::FileSystem::OP_OK);
    ASSERT_EQ(Os::FileSystem::createDirectory(TEST_SLOT_0), Os::FileSystem::OP_OK);
    this->sendCmd_SET_SEQ_NUM(0, 2, 500000);
    ASSERT_CMD_RESPONSE(0, TcSecurityDeframerComponentBase::OPCODE_SET_SEQ_NUM, 2, Fw::CmdResponse::EXECUTION_ERROR);

    // Storage recovers before an intentional COLD_RESET triggers prepareForReboot (with no intervening run tick).
    ASSERT_EQ(Os::FileSystem::removeDirectory(TEST_SLOT_0), Os::FileSystem::OP_OK);
    this->clearHistory();
    this->invoke_to_prepareForReboot(0);

    // Re-configure after reboot must restore 100, never the rejected 500000.
    this->component.configure(TEST_SLOT_BASE);
    ASSERT_EVENTS_SequenceNumberRestoredAhead_SIZE(0);
    this->sendCmd_GET_SEQ_NUM(0, 3);
    ASSERT_EVENTS_SequenceNumberGet_SIZE(1);
    ASSERT_EVENTS_SequenceNumberGet(0, 100u);
}

void TcSecurityDeframerTester ::testWindowInvalidThrottleClearsOnValidParam() {
    this->component.loadParameters();
    this->component.configure(TEST_SLOT_BASE);
    this->clearHistory();

    // Exhaust throttle 2 with two invalid window values.
    this->paramSet_SEQ_NUM_WINDOW(0u, Fw::ParamValid::VALID);
    this->paramSend_SEQ_NUM_WINDOW(0, 0);
    this->paramSet_SEQ_NUM_WINDOW(0x80000000u, Fw::ParamValid::VALID);
    this->paramSend_SEQ_NUM_WINDOW(0, 0);
    ASSERT_EVENTS_SequenceNumberWindowInvalid_SIZE(2);
    ASSERT_EVENTS_SequenceNumberWindowInvalid(0, 0u, DEFAULT_SEQ_NUM_WINDOW);
    ASSERT_EVENTS_SequenceNumberWindowInvalid(1, 0x80000000u, DEFAULT_SEQ_NUM_WINDOW);

    // A third invalid set while still invalid is throttled.
    this->paramSet_SEQ_NUM_WINDOW(0xFFFFFFFFu, Fw::ParamValid::VALID);
    this->paramSend_SEQ_NUM_WINDOW(0, 0);
    ASSERT_EVENTS_SequenceNumberWindowInvalid_SIZE(2);

    // Restoring a valid window must clear the throttle so a later bad set is reported again.
    this->paramSet_SEQ_NUM_WINDOW(DEFAULT_SEQ_NUM_WINDOW, Fw::ParamValid::VALID);
    this->paramSend_SEQ_NUM_WINDOW(0, 0);
    this->clearHistory();

    this->paramSet_SEQ_NUM_WINDOW(0u, Fw::ParamValid::VALID);
    this->paramSend_SEQ_NUM_WINDOW(0, 0);
    ASSERT_EVENTS_SequenceNumberWindowInvalid_SIZE(1);
    ASSERT_EVENTS_SequenceNumberWindowInvalid(0, 0u, DEFAULT_SEQ_NUM_WINDOW);
}

void TcSecurityDeframerTester ::testTornFirstUpgradeSlotFallsBackToLegacy() {
    // Seed a valid legacy single-file counter and a torn/corrupt first-upgrade slot 0 ({Corrupt, Absent}).
    const U32 legacyValue = 1234u;
    ASSERT_EQ(Utilities::FileHelper::writeToFile(TEST_LEGACY_FILE, legacyValue), Os::File::OP_OK);

    U8 tornBytes[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    const Fw::Buffer tornBuf(tornBytes, sizeof(tornBytes));
    ASSERT_EQ(Utilities::FileHelper::writeToFile(TEST_SLOT_0, tornBuf), Os::File::OP_OK);

    this->component.loadParameters();
    this->component.configure(TEST_SLOT_BASE);

    const U32 expected = legacyValue + SequenceStore::kMinRestoreMargin;
    ASSERT_EVENTS_SequenceNumberRestoredAhead_SIZE(1);
    ASSERT_EVENTS_SequenceNumberRestoredAhead(0, expected);

    this->sendCmd_GET_SEQ_NUM(0, 1);
    ASSERT_EVENTS_SequenceNumberGet_SIZE(1);
    ASSERT_EVENTS_SequenceNumberGet(0, expected);
}

void TcSecurityDeframerTester ::testNonFileSlotPathTreatedAsCorrupt() {
    // A directory at slot 0 with a valid record in slot 1 must log a read failure and restore as Backup.
    ASSERT_EQ(Os::FileSystem::createDirectory(TEST_SLOT_0), Os::FileSystem::OP_OK);
    SequenceStore::Record record;
    SequenceStore::encode(700u, record);
    const Fw::Buffer recordBuf(record, sizeof(record));
    ASSERT_EQ(Utilities::FileHelper::writeToFile(TEST_SLOT_1, recordBuf), Os::File::OP_OK);

    this->component.loadParameters();
    this->component.configure(TEST_SLOT_BASE);

    const U32 expected = 700u + SequenceStore::kMinRestoreMargin;
    ASSERT_EVENTS_SequenceNumberReadFailed_SIZE(1);
    ASSERT_EVENTS_SequenceNumberRestoredAhead_SIZE(1);
    ASSERT_EVENTS_SequenceNumberRestoredAhead(0, expected);
}

// ----------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------

void TcSecurityDeframerTester ::cleanTestFiles() {
    for (const char* path : {TEST_SLOT_0, TEST_SLOT_1, TEST_LEGACY_FILE}) {
        (void)Os::FileSystem::removeFile(path);
        (void)Os::FileSystem::removeDirectory(path);
    }
}

bool TcSecurityDeframerTester ::readSlotValue(const char* path, U32& value) {
    SequenceStore::Record record;
    Fw::Buffer buffer(record, sizeof(record));
    if (Utilities::FileHelper::readFromFile(path, buffer) != Os::File::OP_OK) {
        return false;
    }
    return SequenceStore::decode(record, value);
}

}  // namespace Components
