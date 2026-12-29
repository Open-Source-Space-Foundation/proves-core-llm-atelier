// ======================================================================
// \title  test_FatalHandler_FaultLoopCounter.cpp
// \brief  Host unit tests for FatalHandler's FaultLoopCounter state machine
// ======================================================================

#include <gtest/gtest.h>

#include "PROVESFlightControllerReference/Components/FatalHandler/FaultLoopCounter.hpp"

using Components::FaultLoopCounter;

TEST(FaultLoopCounterTest, InvalidMagicDecodesToZero) {
    EXPECT_EQ(FaultLoopCounter::decode(0u), 0u);
    EXPECT_EQ(FaultLoopCounter::decode(0x12340005u), 0u);
    EXPECT_EQ(FaultLoopCounter::decode(0xFFFFFFFFu), 0u);
    EXPECT_EQ(FaultLoopCounter::decode(0x00000003u), 0u);
}

TEST(FaultLoopCounterTest, ValidMagicDecodesAndSaturates) {
    EXPECT_EQ(FaultLoopCounter::encode(0u), FaultLoopCounter::MAGIC);
    EXPECT_EQ(FaultLoopCounter::encode(3u), FaultLoopCounter::MAGIC | 3u);
    EXPECT_EQ(FaultLoopCounter::encode(0x12345u), FaultLoopCounter::MAGIC | FaultLoopCounter::COUNT_MASK);

    EXPECT_EQ(FaultLoopCounter::decode(FaultLoopCounter::MAGIC | 2u), 2u);
    EXPECT_EQ(FaultLoopCounter::incrementWord(0u), FaultLoopCounter::MAGIC | 1u);
    EXPECT_EQ(FaultLoopCounter::incrementWord(0xDEADBEEFu), FaultLoopCounter::MAGIC | 1u);
    EXPECT_EQ(FaultLoopCounter::incrementWord(FaultLoopCounter::MAGIC | 2u), FaultLoopCounter::MAGIC | 3u);
    EXPECT_EQ(FaultLoopCounter::incrementWord(FaultLoopCounter::MAGIC | FaultLoopCounter::COUNT_MASK),
              FaultLoopCounter::MAGIC | FaultLoopCounter::COUNT_MASK);
}

TEST(FaultLoopCounterTest, RebootsImmediatelyBelowLimitThenSuppressesAtThreshold) {
    FaultLoopCounter counter;
    std::uint32_t scratch = 0u;

    for (std::uint32_t expected = 0u; expected < FaultLoopCounter::QUICK_FAULT_LIMIT; expected++) {
        const auto d = counter.onFatalEvent(scratch, false);
        EXPECT_EQ(d.outcome, FaultLoopCounter::FatalOutcome::REBOOT_NOW);
        EXPECT_EQ(d.count, expected);
        EXPECT_EQ(d.nextWord, FaultLoopCounter::encode(expected + 1u));
        EXPECT_TRUE(d.stopHealthyTimer);
        EXPECT_FALSE(d.startSuppressedTimer);
        scratch = d.nextWord;
    }

    // Fourth FATAL (count == 3) suppresses and starts the delayed reboot timer
    const auto firstSuppressed = counter.onFatalEvent(scratch, false);
    EXPECT_EQ(firstSuppressed.outcome, FaultLoopCounter::FatalOutcome::SUPPRESS_START_TIMER);
    EXPECT_EQ(firstSuppressed.count, FaultLoopCounter::QUICK_FAULT_LIMIT);
    EXPECT_EQ(firstSuppressed.nextWord, scratch);
    EXPECT_TRUE(firstSuppressed.stopHealthyTimer);
    EXPECT_TRUE(firstSuppressed.startSuppressedTimer);

    // Subsequent FATAL while timer is running does not restart or extend the timer
    const auto secondSuppressed = counter.onFatalEvent(scratch, true);
    EXPECT_EQ(secondSuppressed.outcome, FaultLoopCounter::FatalOutcome::SUPPRESS_KEEP_TIMER);
    EXPECT_EQ(secondSuppressed.count, FaultLoopCounter::QUICK_FAULT_LIMIT);
    EXPECT_EQ(secondSuppressed.nextWord, scratch);
    EXPECT_TRUE(secondSuppressed.stopHealthyTimer);
    EXPECT_FALSE(secondSuppressed.startSuppressedTimer);
}

TEST(FaultLoopCounterTest, HealthyTimerClearsScratchWhenNotColdResetting) {
    FaultLoopCounter counter;
    std::uint32_t nextWord = 0xDEADBEEFu;
    EXPECT_TRUE(counter.onHealthyTimer(nextWord));
    EXPECT_EQ(nextWord, 0u);
}

TEST(FaultLoopCounterTest, ClearQuickFaultsStopsBothTimersAndZeroesScratch) {
    FaultLoopCounter counter;
    (void)counter.onColdResetStart();
    EXPECT_TRUE(counter.isColdResetPending());

    const auto clear = counter.onClearQuickFaults();
    EXPECT_EQ(clear.nextWord, 0u);
    EXPECT_TRUE(clear.stopHealthyTimer);
    EXPECT_TRUE(clear.stopSuppressedTimer);
    EXPECT_FALSE(counter.isColdResetPending());
}

TEST(FaultLoopCounterTest, ColdResetDefersFatalAndBlocksTimersWithoutClearingScratch) {
    FaultLoopCounter counter;
    const std::uint32_t scratchAtLimit = FaultLoopCounter::encode(FaultLoopCounter::QUICK_FAULT_LIMIT);

    // T=0 of COLD_RESET stops both timers and marks cold reset pending; scratch[0] is NOT cleared
    const auto coldStart = counter.onColdResetStart();
    EXPECT_TRUE(coldStart.stopHealthyTimer);
    EXPECT_TRUE(coldStart.stopSuppressedTimer);
    EXPECT_TRUE(counter.isColdResetPending());

    // A recurring FATAL during the 44-60 s watchdog window must NOT warm-reboot or re-arm the timer
    const auto fatalDuringCold = counter.onFatalEvent(scratchAtLimit, false);
    EXPECT_EQ(fatalDuringCold.outcome, FaultLoopCounter::FatalOutcome::SUPPRESS_COLD_RESET_PENDING);
    EXPECT_EQ(fatalDuringCold.count, FaultLoopCounter::QUICK_FAULT_LIMIT);
    EXPECT_EQ(fatalDuringCold.nextWord, scratchAtLimit);
    EXPECT_TRUE(fatalDuringCold.stopHealthyTimer);
    EXPECT_FALSE(fatalDuringCold.startSuppressedTimer);

    // Even below QUICK_FAULT_LIMIT, a FATAL during a commanded COLD_RESET must not abort the power cycle
    const auto lowCountFatal = counter.onFatalEvent(0u, false);
    EXPECT_EQ(lowCountFatal.outcome, FaultLoopCounter::FatalOutcome::SUPPRESS_COLD_RESET_PENDING);
    EXPECT_EQ(lowCountFatal.nextWord, 0u);
    EXPECT_FALSE(lowCountFatal.startSuppressedTimer);

    // Racing timer callbacks cannot zero scratch or trigger SYS_REBOOT_WARM while COLD_RESET is pending
    std::uint32_t healthyWord = scratchAtLimit;
    EXPECT_FALSE(counter.onHealthyTimer(healthyWord));
    EXPECT_EQ(healthyWord, scratchAtLimit);

    const auto suppressedTimer = counter.onSuppressedRebootTimer(scratchAtLimit);
    EXPECT_FALSE(suppressedTimer.shouldReboot);
    EXPECT_EQ(suppressedTimer.nextWord, scratchAtLimit);

    // When JP6 is open, coldResetFallback calls clearQuickFaults right before SYS_REBOOT_COLD
    const auto fallbackClear = counter.onClearQuickFaults();
    EXPECT_EQ(fallbackClear.nextWord, 0u);
    EXPECT_TRUE(fallbackClear.stopHealthyTimer);
    EXPECT_TRUE(fallbackClear.stopSuppressedTimer);
    EXPECT_FALSE(counter.isColdResetPending());
}

TEST(FaultLoopCounterTest, SuppressedRebootTimerIncrementsAndRebootsNormally) {
    FaultLoopCounter counter;
    const std::uint32_t scratch = FaultLoopCounter::encode(FaultLoopCounter::QUICK_FAULT_LIMIT);
    const auto decision = counter.onSuppressedRebootTimer(scratch);
    EXPECT_TRUE(decision.shouldReboot);
    EXPECT_EQ(decision.nextWord, FaultLoopCounter::encode(FaultLoopCounter::QUICK_FAULT_LIMIT + 1u));
}

TEST(FaultLoopCounterTest, KernelFatalSwitchesToSlowRebootAtThreshold) {
    std::uint32_t scratch = 0u;
    for (std::uint32_t i = 0u; i < FaultLoopCounter::QUICK_FAULT_LIMIT; i++) {
        const auto d = FaultLoopCounter::onKernelFatal(scratch);
        EXPECT_FALSE(d.slowReboot);
        EXPECT_EQ(d.nextWord, FaultLoopCounter::encode(i + 1u));
        scratch = d.nextWord;
    }

    const auto slow = FaultLoopCounter::onKernelFatal(scratch);
    EXPECT_TRUE(slow.slowReboot);
    EXPECT_EQ(slow.nextWord, FaultLoopCounter::encode(FaultLoopCounter::QUICK_FAULT_LIMIT + 1u));
}
