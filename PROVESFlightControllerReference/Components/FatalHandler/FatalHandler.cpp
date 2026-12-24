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
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>

#if defined(CONFIG_SOC_SERIES_RP2350)
#include <hardware/structs/watchdog.h>
#endif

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
// HEALTHY_UPTIME without a fault, and on a commanded reset. Once it reaches QUICK_FAULT_LIMIT, a FATAL event reboots
// only after CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S (the board answers meanwhile, and a hung thread still gets a
// reboot), and a kernel fault reboots only after SLOW_REBOOT_DELAY_S. So a fault that comes back at every boot ends in
// a slow loop that lets the ground in, not in a fast loop that never does.
// ----------------------------------------------------------------------

// DIAGNOSTIC ONLY (B20 bench): stop at the first fault instead of rebooting, so SWD can read the state.
extern "C" {
volatile unsigned int g_diagFatalReason = 0xFFFFFFFFu;     // Zephyr K_ERR_* reason, or 0xF000xxxx for an F' FATAL id
const struct arch_esf* volatile g_diagFatalEsf = nullptr;  // exception frame of a kernel fault
}

static void diagHalt(unsigned int reason, const struct arch_esf* esf) {
    (void)irq_lock();
    g_diagFatalReason = reason;
    g_diagFatalEsf = esf;
    for (;;) {
        __asm__ volatile("nop");
    }
}

namespace {

constexpr U32 QUICK_FAULT_MAGIC = 0xB20F0000u;  //!< Upper half marks a valid count; anything else reads as 0
constexpr U32 QUICK_FAULT_MASK = 0xFFFFu;
constexpr U32 QUICK_FAULT_LIMIT = 3;
// Below the external watchdog's 44 s, which would power-cycle the board and clear the count
constexpr U32 SLOW_REBOOT_DELAY_S = 30;
#define HEALTHY_UPTIME K_MINUTES(10)

#if defined(CONFIG_SOC_SERIES_RP2350)
// Watchdog scratch 0: kept through SYSRESETREQ, cleared by power-on reset. The bootrom uses scratch 4 to 7.
U32 resetScratchGet() {
    return watchdog_hw->scratch[0];
}
void resetScratchSet(U32 value) {
    watchdog_hw->scratch[0] = value;
}
#elif defined(CONFIG_PROVES_RESET_SCRATCH_SIM)
extern "C" uint32_t reset_scratch_sim_host_get(void);
extern "C" void reset_scratch_sim_host_set(uint32_t value);
U32 resetScratchGet() {
    return reset_scratch_sim_host_get();
}
void resetScratchSet(U32 value) {
    reset_scratch_sim_host_set(value);
}
#else
// No word survives a reboot here: every fault reboots at once.
U32 resetScratchGet() {
    return 0;
}
void resetScratchSet(U32 value) {
    ARG_UNUSED(value);
}
#endif

U32 quickFaults() {
    const U32 word = resetScratchGet();
    return ((word & ~QUICK_FAULT_MASK) == QUICK_FAULT_MAGIC) ? (word & QUICK_FAULT_MASK) : 0;
}

void countQuickFault() {
    const U32 count = quickFaults();
    resetScratchSet(QUICK_FAULT_MAGIC | ((count < QUICK_FAULT_MASK) ? count + 1 : count));
}

void clearQuickFaultsOnTimer(struct k_timer* timer) {
    ARG_UNUSED(timer);
    resetScratchSet(0);
}

void rebootAfterSuppressedFatal(struct k_timer* timer) {
    ARG_UNUSED(timer);
    countQuickFault();
    sys_reboot(SYS_REBOOT_WARM);
}

K_TIMER_DEFINE(s_healthyTimer, clearQuickFaultsOnTimer, nullptr);
K_TIMER_DEFINE(s_suppressedRebootTimer, rebootAfterSuppressedFatal, nullptr);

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
    diagHalt(0xF0000000u | (Id & 0x0FFFFFFFu), nullptr);
    const U32 count = quickFaults();
    if (count >= QUICK_FAULT_LIMIT) {
        // The same fault came back at every boot. Stay up for a while so the ground can get in; a later FATAL does
        // not push the reboot out. This boot is not healthy, so the count must not clear.
        k_timer_stop(&s_healthyTimer);
        if (k_timer_remaining_get(&s_suppressedRebootTimer) == 0) {
            k_timer_start(&s_suppressedRebootTimer, K_SECONDS(CONFIG_PROVES_SUPPRESSED_FATAL_REBOOT_S), K_NO_WAIT);
        }
        this->log_WARNING_HI_FatalRebootSuppressed(Id, count, k_timer_remaining_get(&s_suppressedRebootTimer) / 1000U);
        return;
    }
    Fw::Logger::log("FATAL %" PRI_FwEventIdType " handled.\n", Id);
    countQuickFault();
    // Reboot at once: the faulted software must not keep running. No prepareForReboot, so ModeManager
    // sees an unclean shutdown and boots into SYSTEM_FAULT safe mode.
    sys_reboot(SYS_REBOOT_WARM);
}

void FatalHandler::clearQuickFaults_handler(const FwIndexType portNum) {
    resetScratchSet(0);
}

}  // namespace Components

// Replaces Zephyr's weak handler, which halts the CPU with interrupts locked and leaves recovery to the external
// watchdog (absent when JP6 is open). Hard faults, MPU and stack-guard faults, k_panic, __ASSERT and, on the
// flight board, failed FW_ASSERTs (FW_ASSERTIONS_ALWAYS_ABORT: abort -> k_panic) all end here.
// The faulted thread cannot continue, so these always reboot, but slowly once the fault loop limit is reached.
extern "C" void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf* esf) {
    diagHalt(reason, esf);
    const U32 count = quickFaults();
    countQuickFault();
    if (count >= QUICK_FAULT_LIMIT) {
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
