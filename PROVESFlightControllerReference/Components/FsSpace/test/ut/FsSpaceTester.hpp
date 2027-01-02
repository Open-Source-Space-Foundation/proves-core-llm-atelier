// ======================================================================
// \title  FsSpaceTester.hpp
// \brief  hpp file for FsSpace component test harness implementation class
// ======================================================================

#ifndef Components_FsSpaceTester_HPP
#define Components_FsSpaceTester_HPP

#include "PROVESFlightControllerReference/Components/FsSpace/FsSpace.hpp"
#include "PROVESFlightControllerReference/Components/FsSpace/FsSpaceGTestBase.hpp"

namespace Components {

class FsSpaceTester final : public FsSpaceGTestBase {
  public:
    // ----------------------------------------------------------------------
    // Constants
    // ----------------------------------------------------------------------

    // Maximum size of histories storing events, telemetry, and port outputs
    static const FwSizeType MAX_HISTORY_SIZE = 10;

    // Instance ID supplied to the component instance under test
    static const FwEnumStoreType TEST_INSTANCE_ID = 0;

  public:
    // ----------------------------------------------------------------------
    // Construction and destruction
    // ----------------------------------------------------------------------

    //! Construct object FsSpaceTester
    FsSpaceTester();

    //! Destroy object FsSpaceTester
    ~FsSpaceTester();

  public:
    // ----------------------------------------------------------------------
    // Tests
    // ----------------------------------------------------------------------

    //! configure() copies the path and run() emits valid TotalSpace and FreeSpace telemetry
    void testConfigureAndValidPathEmitsTelemetry();

    //! Failed getFreeSpace logs throttled FreeSpaceReadFailed and does not overwrite telemetry
    void testErrorEmitsThrottledEventAndPreservesTelemetry();

    //! A succeeding run clears the FreeSpaceReadFailed throttle and resumes telemetry
    void testRecoveryClearsThrottleAndResumesTelemetry();

    //! Unconfigured run and null/empty configure arguments trigger FW_ASSERT
    void testAssertPaths();

  private:
    // ----------------------------------------------------------------------
    // Helper functions
    // ----------------------------------------------------------------------

    //! Connect ports
    void connectPorts();

    //! Initialize components
    void initComponents();

  private:
    // ----------------------------------------------------------------------
    // Member variables
    // ----------------------------------------------------------------------

    //! The component under test
    FsSpace component;
};

}  // namespace Components

#endif
