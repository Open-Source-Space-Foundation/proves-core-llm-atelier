// ======================================================================
// \title  TcSecurityDeframerTester.hpp
// \brief  hpp file for TcSecurityDeframer component test harness implementation class
// ======================================================================

#ifndef Components_TcSecurityDeframerTester_HPP
#define Components_TcSecurityDeframerTester_HPP

#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/TcSecurityDeframer.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/TcSecurityDeframerGTestBase.hpp"

namespace Components {

class TcSecurityDeframerTester final : public TcSecurityDeframerGTestBase {
  public:
    static const FwSizeType MAX_HISTORY_SIZE = 100;
    static const FwEnumStoreType TEST_INSTANCE_ID = 0;

    static constexpr const char* TEST_SLOT_BASE = "TcSecurityDeframerTester_seq";
    static constexpr const char* TEST_SLOT_0 = "TcSecurityDeframerTester_seq.0";
    static constexpr const char* TEST_SLOT_1 = "TcSecurityDeframerTester_seq.1";
    static constexpr const char* TEST_LEGACY_FILE = "TcSecurityDeframerTester_legacy_sequence_number.txt";

  public:
    TcSecurityDeframerTester();
    ~TcSecurityDeframerTester();

  public:
    // ----------------------------------------------------------------------
    // Tests
    // ----------------------------------------------------------------------

    //! A failed second-slot write during SET_SEQ_NUM is healed on both slots at the next run tick
    void testSetSeqNumPartialSlotFailureHealsOnRun();

    //! A failed second-slot write during SET_SEQ_NUM is healed on both slots at prepareForReboot
    void testSetSeqNumPartialSlotFailureHealsOnPrepareForReboot();

    //! Restoring a valid SEQ_NUM_WINDOW clears the SequenceNumberWindowInvalid throttle latch
    void testWindowInvalidThrottleClearsOnValidParam();

    //! A torn first-upgrade slot write ({Corrupt, Absent}) still falls back to the valid legacy file
    void testTornFirstUpgradeSlotFallsBackToLegacy();

    //! A non-file entry (directory) at a slot path is reported as read failure and treated as corrupt
    void testNonFileSlotPathTreatedAsCorrupt();

  private:
    // ----------------------------------------------------------------------
    // Helpers
    // ----------------------------------------------------------------------

    void connectPorts();
    void initComponents();

    //! Remove all test slot files/directories and the legacy file
    void cleanTestFiles();

    //! Read and decode a slot file on disk
    bool readSlotValue(const char* path, U32& value);

  private:
    TcSecurityDeframer component;
};

}  // namespace Components

#endif
