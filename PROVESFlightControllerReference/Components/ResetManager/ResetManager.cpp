// ======================================================================
// \title  ResetManager.cpp
// \author nate
// \brief  cpp file for ResetManager component implementation class
// ======================================================================

#include "PROVESFlightControllerReference/Components/ResetManager/ResetManager.hpp"

#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>

namespace Components {

namespace {

// Longer than the external watchdog's timeout (44 s measured on a v5e bench board), so the watchdog
// power-cycles the board first when JP6 is bridged. With JP6 open, this MCU reset is the only reset.
constexpr U32 COLD_RESET_FALLBACK_MS = 60000;

void coldResetFallback(struct k_timer*) {
    sys_reboot(SYS_REBOOT_COLD);
}

K_TIMER_DEFINE(s_coldResetFallback, coldResetFallback, nullptr);

// Recurses well past a 4 KiB thread stack. The volatile buffer keeps each frame on the stack.
U32 overflowStack(U32 depth) {
    volatile U8 frame[256];
    frame[0] = static_cast<U8>(depth);
    if (depth == 0) {
        return frame[0];
    }
    return overflowStack(depth - 1) + frame[0];
}

}  // namespace

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

ResetManager ::ResetManager(const char* const compName) : ResetManagerComponentBase(compName) {}

ResetManager ::~ResetManager() {}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void ResetManager ::coldReset_handler(FwIndexType portNum) {
    this->handleColdReset();
}

void ResetManager ::warmReset_handler(FwIndexType portNum) {
    this->handleWarmReset();
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void ResetManager ::COLD_RESET_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    this->handleColdReset();
    // The board keeps running until the watchdog cuts power, so the response gets downlinked
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void ResetManager ::WARM_RESET_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    this->handleWarmReset();

    // The command response will not be received since the system is resetting
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
}

void ResetManager ::INJECT_FAULT_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Components::FaultKind& kind) {
    if (!IS_ENABLED(CONFIG_PROVES_FAULT_INJECTION)) {
        this->log_WARNING_LO_FaultInjectionDisabled();
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    this->log_WARNING_HI_FaultInjected(kind);
    // The deframers persist their counter only on the 1 Hz tick, and the fault reboots before it
    for (FwIndexType port = 0; port < this->getNum_persistReplayCounter_OutputPorts(); port++) {
        if (this->isConnected_persistReplayCounter_OutputPort(port)) {
            this->persistReplayCounter_out(port);
        }
    }
    switch (kind.e) {
        case Components::FaultKind::FATAL_EVENT:
            // FatalHandler reboots once the event logger hands it the FATAL
            this->log_FATAL_InjectedFatal();
            this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
            return;
        case Components::FaultKind::FAILED_ASSERT:
            FW_ASSERT(0, static_cast<FwAssertArgType>(kind.e));
            break;
        case Components::FaultKind::KERNEL_PANIC:
            k_panic();
            break;
        case Components::FaultKind::STACK_OVERFLOW:
            // 64 frames of 256 B is 16 KiB, four times a pooled F' thread stack
            (void)overflowStack(64);
            break;
        default:
            FW_ASSERT(0, static_cast<FwAssertArgType>(kind.e));
            break;
    }
    // Only reached when the fault path failed to reboot, e.g. STACK_OVERFLOW on native_sim, which has no stack guard
    this->log_WARNING_HI_FaultNotTriggered(kind);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
}

// ----------------------------------------------------------------------
// Private helper methods
// ----------------------------------------------------------------------

void ResetManager ::handleColdReset() {
    // Log the cold reset event
    this->log_ACTIVITY_HI_INITIATE_COLD_RESET();

    this->notifyPrepareForReboot();

    // sys_reboot(SYS_REBOOT_COLD) on the RP2350 only resets the MCU, like WARM. A cold reset must also
    // power-cycle the peripherals (a stuck I2C device), which only the external watchdog can do.
    if (this->isConnected_stopWatchdog_OutputPort(0)) {
        this->stopWatchdog_out(0);
    }
    // A repeated COLD_RESET must not push the fallback out
    if (k_timer_remaining_get(&s_coldResetFallback) == 0) {
        k_timer_start(&s_coldResetFallback, K_MSEC(COLD_RESET_FALLBACK_MS), K_NO_WAIT);
    }
}

void ResetManager ::handleWarmReset() {
    // Log the warm reset event
    this->log_ACTIVITY_HI_INITIATE_WARM_RESET();

    this->notifyPrepareForReboot();

    sys_reboot(SYS_REBOOT_WARM);
}

void ResetManager ::notifyPrepareForReboot() {
    // A commanded reset is deliberate, not a fault: start the fault reboot count over
    if (this->isConnected_clearQuickFaults_OutputPort(0)) {
        this->clearQuickFaults_out(0);
    }
    // Let connected components persist state (ModeManager clean-shutdown flag, TcSecurityDeframer
    // sequence number) before the reboot takes effect
    for (FwIndexType port = 0; port < this->getNum_prepareForReboot_OutputPorts(); port++) {
        if (this->isConnected_prepareForReboot_OutputPort(port)) {
            this->prepareForReboot_out(port);
        }
    }
}

}  // namespace Components
