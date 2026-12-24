// ======================================================================
// \title  FatalHandlerImpl.cpp
// \author mstarch
// \brief  cpp file for FatalHandler component implementation class
//
// \copyright
// Copyright 2009-2015, by the California Institute of Technology.
// ALL RIGHTS RESERVED.  United States Government Sponsorship
// acknowledged.
//
// ======================================================================

#include <Fw/FPrimeBasicTypes.hpp>
#include <Fw/Logger/Logger.hpp>
#include <PROVESFlightControllerReference/Components/FatalHandler/FatalHandler.hpp>

#include <zephyr/fatal.h>
#include <zephyr/sys/reboot.h>

// Before AssertFatalAdapter registers its hook, a failed FW_ASSERT ends in assert(false), which NDEBUG compiles
// out. Flight builds must keep asserts.
#ifdef NDEBUG
#error "NDEBUG disables FW_ASSERT; build without CMAKE_BUILD_TYPE=Release"
#endif

namespace Components {

// ----------------------------------------------------------------------
// Construction, initialization, and destruction
// ----------------------------------------------------------------------

FatalHandler ::FatalHandler(const char* const compName) : FatalHandlerComponentBase(compName) {}

FatalHandler ::~FatalHandler() {}

void FatalHandler::FatalReceive_handler(const FwIndexType portNum, FwEventIdType Id) {
    Fw::Logger::log("FATAL %" PRI_FwEventIdType " handled.\n", Id);
    // Reboot at once: the faulted software must not keep running. No prepareForReboot, so ModeManager
    // sees an unclean shutdown and boots into SYSTEM_FAULT safe mode.
    sys_reboot(SYS_REBOOT_WARM);
}

}  // namespace Components

// Replaces Zephyr's weak handler, which halts the CPU with interrupts locked and leaves recovery to the external
// watchdog (absent when JP6 is open). Hard faults, MPU and stack-guard faults, k_panic, __ASSERT and, on the
// flight board, failed FW_ASSERTs (FW_ASSERTIONS_ALWAYS_ABORT: abort -> k_panic) all end here.
extern "C" void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf* esf) {
    ARG_UNUSED(reason);
    ARG_UNUSED(esf);
    sys_reboot(SYS_REBOOT_WARM);
}
