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
#include <PROVESFlightControllerReference/Components/FatalHandler/FaultLoopCounter.hpp>
#include <PROVESFlightControllerReference/Components/FatalHandler/ResetScratch.hpp>

#include <zephyr/fatal.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>

#if defined(CONFIG_ARCH_POSIX)
extern "C" void arch_busy_wait(uint32_t usec_to_wait);  // native_sim's busy wait, which advances simulated time
#endif

// Before AssertFatalAdapter registers its hook, a failed FW_ASSERT ends in assert(false), which NDEBUG compiles
// out. Flight builds must keep asserts.
#ifdef NDEBUG
#error "NDEBUG disables FW_ASSERT; build without CMAKE_BUILD_TYPE=Release"
#endif

// ----------------------------------------------------------------------
// Fault reboot loop limit
//
// A word that survives a warm reboot but not a power cycle counts fault reboots. The count clears after
// HEALTHY_UPTIME without a fault, on WARM_RESET, and right before the COLD_RESET fallback MCU reset (with JP6
// bridged, the external watchdog power cycle clears it automatically). Once the count reaches QUICK_FAULT_LIMIT,
// a FATAL event reboots only after CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S (the board answers meanwhile, and a
// hung thread still gets a reboot), and a kernel fault reboots only after SLOW_REBOOT_DELAY_S.
// ----------------------------------------------------------------------

namespace {

// Below the external watchdog's 44 s, which would power-cycle the board and clear the count
constexpr U32 SLOW_REBOOT_DELAY_S = 30;
#define HEALTHY_UPTIME K_MINUTES(10)

Components::FaultLoopCounter s_faultLoop;

void clearQuickFaultsOnTimer(struct k_timer* timer);
void rebootAfterSuppressedFatal(struct k_timer* timer);

K_TIMER_DEFINE(s_healthyTimer, clearQuickFaultsOnTimer, nullptr);
K_TIMER_DEFINE(s_suppressedRebootTimer, rebootAfterSuppressedFatal, nullptr);

void clearQuickFaultsOnTimer(struct k_timer* timer) {
    ARG_UNUSED(timer);
    const unsigned int key = irq_lock();
    U32 nextWord = 0;
    if (s_faultLoop.onHealthyTimer(nextWord)) {
        Components::resetScratchSet(nextWord);
    }
    irq_unlock(key);
}

void rebootAfterSuppressedFatal(struct k_timer* timer) {
    ARG_UNUSED(timer);
    const unsigned int key = irq_lock();
    const Components::FaultLoopCounter::SuppressedTimerDecision decision =
        s_faultLoop.onSuppressedRebootTimer(Components::resetScratchGet());
    if (!decision.shouldReboot) {
        irq_unlock(key);
        return;
    }
    Components::resetScratchSet(decision.nextWord);
    irq_unlock(key);
    sys_reboot(SYS_REBOOT_WARM);
}

int startHealthyTimer() {
    k_timer_start(&s_healthyTimer, HEALTHY_UPTIME, K_NO_WAIT);
    return 0;
}

}  // namespace

SYS_INIT(startHealthyTimer, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

namespace Components {

// ----------------------------------------------------------------------
// Construction, initialization, and destruction
// ----------------------------------------------------------------------

FatalHandler ::FatalHandler(const char* const compName) : FatalHandlerComponentBase(compName) {}

FatalHandler ::~FatalHandler() {}

void FatalHandler::FatalReceive_handler(const FwIndexType portNum, FwEventIdType Id) {
    ARG_UNUSED(portNum);
    const unsigned int key = irq_lock();
    // Stop s_healthyTimer before reading scratch[0] so the 10-minute timer ISR cannot zero the count mid-decision.
    k_timer_stop(&s_healthyTimer);
    const U32 rawWord = resetScratchGet();
    const bool suppressedTimerActive = k_timer_remaining_get(&s_suppressedRebootTimer) > 0;
    const FaultLoopCounter::FatalDecision decision = s_faultLoop.onFatalEvent(rawWord, suppressedTimerActive);
    U32 rebootInS = 0;
    if (decision.outcome == FaultLoopCounter::FatalOutcome::REBOOT_NOW) {
        resetScratchSet(decision.nextWord);
    } else {
        if (decision.startSuppressedTimer) {
            k_timer_start(&s_suppressedRebootTimer, K_SECONDS(CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S), K_NO_WAIT);
        }
        rebootInS = k_timer_remaining_get(&s_suppressedRebootTimer) / 1000U;
    }
    irq_unlock(key);

    if (decision.outcome != FaultLoopCounter::FatalOutcome::REBOOT_NOW) {
        this->log_WARNING_HI_FatalRebootSuppressed(Id, decision.count, rebootInS);
        return;
    }

    Fw::Logger::log("FATAL %" PRI_FwEventIdType " handled.\n", Id);
    // Reboot at once: the faulted software must not keep running. No markCleanShutdown, so ModeManager
    // sees an unclean shutdown and boots into SYSTEM_FAULT safe mode.
    sys_reboot(SYS_REBOOT_WARM);
}

void FatalHandler::clearQuickFaults_handler(const FwIndexType portNum) {
    ARG_UNUSED(portNum);
    const unsigned int key = irq_lock();
    const FaultLoopCounter::ClearDecision decision = s_faultLoop.onClearQuickFaults();
    if (decision.stopHealthyTimer) {
        k_timer_stop(&s_healthyTimer);
    }
    if (decision.stopSuppressedTimer) {
        k_timer_stop(&s_suppressedRebootTimer);
    }
    resetScratchSet(decision.nextWord);
    irq_unlock(key);
}

void FatalHandler::deferFaultReboot_handler(const FwIndexType portNum) {
    ARG_UNUSED(portNum);
    const unsigned int key = irq_lock();
    const FaultLoopCounter::ColdResetDecision decision = s_faultLoop.onColdResetStart();
    if (decision.stopHealthyTimer) {
        k_timer_stop(&s_healthyTimer);
    }
    if (decision.stopSuppressedTimer) {
        k_timer_stop(&s_suppressedRebootTimer);
    }
    irq_unlock(key);
}

}  // namespace Components

// Replaces Zephyr's weak handler, which halts the CPU with interrupts locked and leaves recovery to the external
// watchdog (absent when JP6 is open). Hard faults, MPU and stack-guard faults, k_panic, __ASSERT and, on the
// flight board, failed FW_ASSERTs (FW_ASSERTIONS_ALWAYS_ABORT: abort -> k_panic) all end here.
// The faulted thread cannot continue, so these always reboot, but slowly once the fault loop limit is reached.
extern "C" void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf* esf) {
    ARG_UNUSED(reason);
    ARG_UNUSED(esf);
    const unsigned int key = irq_lock();
    const Components::FaultLoopCounter::KernelFatalDecision decision =
        Components::FaultLoopCounter::onKernelFatal(Components::resetScratchGet());
    Components::resetScratchSet(decision.nextWord);
    irq_unlock(key);

    if (decision.slowReboot) {
        // Interrupts are already locked here. 1 s steps: one 32-bit busy wait cannot exceed 2^32 cycles (28 s)
        for (U32 second = 0; second < SLOW_REBOOT_DELAY_S; second++) {
#if defined(CONFIG_ARCH_POSIX)
            arch_busy_wait(1000U * 1000U);  // k_busy_wait does not link into the native_sim image
#else
            k_busy_wait(1000U * 1000U);
#endif
        }
    }
    sys_reboot(SYS_REBOOT_WARM);
}
