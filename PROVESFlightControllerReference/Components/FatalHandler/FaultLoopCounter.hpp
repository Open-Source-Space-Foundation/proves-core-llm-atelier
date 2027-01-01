// ======================================================================
// \title  FaultLoopCounter.hpp
// \brief  Pure state machine for FatalHandler's persistent fault-loop limiter
// ======================================================================

#ifndef Components_FatalHandler_FaultLoopCounter_HPP
#define Components_FatalHandler_FaultLoopCounter_HPP

#include <cstdint>

namespace Components {

//! Pure state machine for FatalHandler's quick-fault reboot counter and COLD_RESET deferral.
//! Free of Zephyr headers so it can be verified directly under host unit tests.
class FaultLoopCounter {
  public:
    static constexpr std::uint32_t MAGIC = 0xB20F0000u;     //!< Upper half marks a valid count; anything else is 0
    static constexpr std::uint32_t COUNT_MASK = 0xFFFFu;    //!< Lower 16 bits hold the saturated fault count
    static constexpr std::uint32_t QUICK_FAULT_LIMIT = 3u;  //!< Threshold where fast reboots switch to suppression

    enum class FatalOutcome {
        REBOOT_NOW,                   //!< Increment scratch word and reboot warm immediately
        SUPPRESS_START_TIMER,         //!< Suppress reboot and start the delayed suppressed-reboot timer
        SUPPRESS_KEEP_TIMER,          //!< Suppress reboot without extending the already-running timer
        SUPPRESS_COLD_RESET_PENDING,  //!< COLD_RESET is in flight; suppress without arming a warm-reboot timer
    };

    struct FatalDecision {
        FatalOutcome outcome;
        std::uint32_t count;        //!< Decoded quick-fault count before this event
        std::uint32_t nextWord;     //!< Scratch word to persist (incremented on REBOOT_NOW, unchanged otherwise)
        bool stopHealthyTimer;      //!< Caller must stop s_healthyTimer before reading or on decision
        bool startSuppressedTimer;  //!< Caller must start s_suppressedRebootTimer
    };

    struct ClearDecision {
        std::uint32_t nextWord;    //!< Always 0
        bool stopHealthyTimer;     //!< Always true
        bool stopSuppressedTimer;  //!< Always true
    };

    struct ColdResetDecision {
        bool stopHealthyTimer;     //!< Prevents healthy timer from clearing scratch[0] during countdown
        bool stopSuppressedTimer;  //!< Prevents suppressed timer from preempting COLD_RESET with WARM reboot
    };

    struct SuppressedTimerDecision {
        bool shouldReboot;       //!< False when COLD_RESET is already pending
        std::uint32_t nextWord;  //!< Incremented word when shouldReboot is true
    };

    struct KernelFatalDecision {
        bool slowReboot;         //!< True when count >= QUICK_FAULT_LIMIT (sleep SLOW_REBOOT_DELAY_S)
        std::uint32_t nextWord;  //!< Always incremented
    };

    //! Decode a raw scratch word; any word without MAGIC reads as 0.
    static std::uint32_t decode(std::uint32_t rawWord);

    //! Encode a count with MAGIC, clamped to COUNT_MASK.
    static std::uint32_t encode(std::uint32_t count);

    //! Return the encoded word for decode(rawWord) + 1 (saturated at COUNT_MASK).
    static std::uint32_t incrementWord(std::uint32_t rawWord);

    //! Decide how FatalReceive_handler should act on a FATAL event.
    FatalDecision onFatalEvent(std::uint32_t rawWord, bool suppressedTimerActive) const;

    //! Handle the 10-minute healthy uptime timer firing. Returns false if COLD_RESET is pending.
    bool onHealthyTimer(std::uint32_t& nextWordOut) const;

    //! Handle clearQuickFaults (WARM_RESET or COLD_RESET fallback right before SYS_REBOOT_COLD).
    ClearDecision onClearQuickFaults();

    //! Handle COLD_RESET initiation (T=0): stops timers and defers FATAL reboots without clearing scratch[0].
    ColdResetDecision onColdResetStart();

    //! Handle s_suppressedRebootTimer expiry.
    SuppressedTimerDecision onSuppressedRebootTimer(std::uint32_t rawWord) const;

    //! Handle a Zephyr kernel fatal error (hard fault, MPU/stack guard, k_panic, failed FW_ASSERT).
    static KernelFatalDecision onKernelFatal(std::uint32_t rawWord);

    //! True between onColdResetStart() and onClearQuickFaults().
    bool isColdResetPending() const { return this->m_coldResetPending; }

  private:
    bool m_coldResetPending = false;
};

}  // namespace Components

#endif  // Components_FatalHandler_FaultLoopCounter_HPP
