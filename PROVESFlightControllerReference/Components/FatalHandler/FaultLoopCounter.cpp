// ======================================================================
// \title  FaultLoopCounter.cpp
// \brief  Pure state machine for FatalHandler's persistent fault-loop limiter
// ======================================================================

#include "PROVESFlightControllerReference/Components/FatalHandler/FaultLoopCounter.hpp"

namespace Components {

constexpr std::uint32_t FaultLoopCounter::MAGIC;
constexpr std::uint32_t FaultLoopCounter::COUNT_MASK;
constexpr std::uint32_t FaultLoopCounter::QUICK_FAULT_LIMIT;

std::uint32_t FaultLoopCounter::decode(std::uint32_t rawWord) {
    return ((rawWord & ~COUNT_MASK) == MAGIC) ? (rawWord & COUNT_MASK) : 0u;
}

std::uint32_t FaultLoopCounter::encode(std::uint32_t count) {
    const std::uint32_t clamped = (count > COUNT_MASK) ? COUNT_MASK : count;
    return MAGIC | clamped;
}

std::uint32_t FaultLoopCounter::incrementWord(std::uint32_t rawWord) {
    const std::uint32_t count = decode(rawWord);
    const std::uint32_t next = (count < COUNT_MASK) ? (count + 1u) : count;
    return MAGIC | next;
}

FaultLoopCounter::FatalDecision FaultLoopCounter::onFatalEvent(std::uint32_t rawWord,
                                                               bool suppressedTimerActive) const {
    const std::uint32_t count = decode(rawWord);
    if (this->m_coldResetPending) {
        // A COLD_RESET power cycle is already counting down; never preempt it with a warm reboot
        // and never re-arm the suppressed-FATAL warm-reboot timer.
        return {FatalOutcome::SUPPRESS_COLD_RESET_PENDING, count, rawWord, true, false};
    }
    if (count >= QUICK_FAULT_LIMIT) {
        if (!suppressedTimerActive) {
            return {FatalOutcome::SUPPRESS_START_TIMER, count, rawWord, true, true};
        }
        return {FatalOutcome::SUPPRESS_KEEP_TIMER, count, rawWord, true, false};
    }
    return {FatalOutcome::REBOOT_NOW, count, incrementWord(rawWord), true, false};
}

bool FaultLoopCounter::onHealthyTimer(std::uint32_t& nextWordOut) const {
    if (this->m_coldResetPending) {
        return false;
    }
    nextWordOut = 0u;
    return true;
}

FaultLoopCounter::ClearDecision FaultLoopCounter::onClearQuickFaults() {
    this->m_coldResetPending = false;
    return {0u, true, true};
}

FaultLoopCounter::ColdResetDecision FaultLoopCounter::onColdResetStart() {
    this->m_coldResetPending = true;
    return {true, true};
}

FaultLoopCounter::SuppressedTimerDecision FaultLoopCounter::onSuppressedRebootTimer(std::uint32_t rawWord) const {
    if (this->m_coldResetPending) {
        return {false, rawWord};
    }
    return {true, incrementWord(rawWord)};
}

FaultLoopCounter::KernelFatalDecision FaultLoopCounter::onKernelFatal(std::uint32_t rawWord) {
    const std::uint32_t count = decode(rawWord);
    return {count >= QUICK_FAULT_LIMIT, incrementWord(rawWord)};
}

}  // namespace Components
