#include <gtest/gtest.h>

#include <array>
#include <chrono>

#include "PROVESFlightControllerReference/Components/DetumbleManager/BDot.hpp"

using Components::BDot;

// Standard sampling period for tests (100 Hz = 10 ms = 10000 us)
const std::chrono::microseconds SAMPLING_PERIOD_US(10000);

TEST(BDotTest, SamplingCompleteAndTimeDelta) {
    BDot bdot;

    // Configure with arbitrary but valid parameters
    const double gain = 1.0;
    bdot.configure(gain, SAMPLING_PERIOD_US);

    // Add 5 samples with increasing timestamps
    for (std::size_t i = 0; i < 5; ++i) {
        std::array<double, 3> b_field = {static_cast<double>(i), 0.0, 0.0};
        bdot.addSample(b_field, SAMPLING_PERIOD_US * static_cast<long long>(i));
    }

    EXPECT_TRUE(bdot.samplingComplete());
    EXPECT_EQ(bdot.getSampleSpacing(), SAMPLING_PERIOD_US);
}

TEST(BDotTest, MagneticMomentLinearXAxis) {
    BDot bdot;

    const double gain = 2.0;
    bdot.configure(gain, SAMPLING_PERIOD_US);

    const double slope_x = 10.0;  // dB/dt in G/s
    const double dt_seconds = SAMPLING_PERIOD_US.count() / 1e6;

    // Create 5 samples forming a linear ramp in X
    for (std::size_t i = 0; i < 5; ++i) {
        double bx = slope_x * dt_seconds * static_cast<double>(i);
        std::array<double, 3> b_field = {bx, 0.0, 0.0};
        bdot.addSample(b_field, SAMPLING_PERIOD_US * static_cast<long long>(i));
    }

    auto moment = bdot.getMagneticMoment();

    // For a linear ramp, the 5-point central difference should recover the slope
    double expected_bdot_x = slope_x;
    double expected_moment_x = -gain * expected_bdot_x;

    EXPECT_NEAR(moment[0], expected_moment_x, 1e-6);
    EXPECT_NEAR(moment[1], 0.0, 1e-6);
    EXPECT_NEAR(moment[2], 0.0, 1e-6);
}

TEST(BDotTest, MagneticMomentLinearMultiAxis) {
    BDot bdot;

    const double gain = -1.5;
    bdot.configure(gain, SAMPLING_PERIOD_US);

    const double slope_x = 5.0;
    const double slope_y = -3.0;
    const double slope_z = 2.0;
    const double dt_seconds = SAMPLING_PERIOD_US.count() / 1e6;

    // Create 5 samples forming independent linear ramps on each axis
    for (std::size_t i = 0; i < 5; ++i) {
        double t_index = static_cast<double>(i);
        std::array<double, 3> b_field = {
            slope_x * dt_seconds * t_index,
            slope_y * dt_seconds * t_index,
            slope_z * dt_seconds * t_index,
        };
        bdot.addSample(b_field, SAMPLING_PERIOD_US * static_cast<long long>(i));
    }

    auto moment = bdot.getMagneticMoment();

    double expected_bdot_x = slope_x;
    double expected_bdot_y = slope_y;
    double expected_bdot_z = slope_z;

    EXPECT_NEAR(moment[0], -gain * expected_bdot_x, 1e-6);
    EXPECT_NEAR(moment[1], -gain * expected_bdot_y, 1e-6);
    EXPECT_NEAR(moment[2], -gain * expected_bdot_z, 1e-6);
}

TEST(BDotTest, EmptySampleSetCanBeReused) {
    BDot bdot;

    const double gain = 1.0;
    bdot.configure(gain, SAMPLING_PERIOD_US);

    // First fill
    for (std::size_t i = 0; i < 5; ++i) {
        std::array<double, 3> b_field = {static_cast<double>(i), 0.0, 0.0};
        bdot.addSample(b_field, SAMPLING_PERIOD_US * static_cast<long long>(i));
    }
    EXPECT_TRUE(bdot.samplingComplete());

    // Clear and ensure we can start over
    bdot.emptySampleSet();

    for (std::size_t i = 0; i < 5; ++i) {
        std::array<double, 3> b_field = {static_cast<double>(i + 10), 0.0, 0.0};
        bdot.addSample(b_field, SAMPLING_PERIOD_US * static_cast<long long>(i));
    }

    EXPECT_TRUE(bdot.samplingComplete());
}

namespace {
// Feeds BDot reads of a field ramping at slope_x G/s on X, one read every read_period, until the set is full.
// Returns the number of reads it took.
std::size_t fillWithRamp(BDot& bdot,
                         double slope_x,
                         std::chrono::microseconds start,
                         std::chrono::microseconds read_period) {
    std::size_t reads = 0;
    while (!bdot.samplingComplete() && reads < 100) {
        const std::chrono::microseconds t = start + read_period * static_cast<long long>(reads);
        bdot.addSample({slope_x * static_cast<double>((t - start).count()) / 1e6, 0.0, 0.0}, t);
        reads++;
    }
    return reads;
}
}  // namespace

// DetumbleManager reads once per 50 Hz tick, so samples are 20 ms apart even though the
// magnetometer outputs every 10 ms. The derivative must use the 20 ms the samples really span.
TEST(BDotTest, DerivativeUsesMeasuredSampleSpacing) {
    BDot bdot;
    const double gain = 1.0;
    bdot.configure(gain, SAMPLING_PERIOD_US);

    fillWithRamp(bdot, 10.0, std::chrono::microseconds(0), std::chrono::microseconds(20000));

    EXPECT_EQ(bdot.getSampleSpacing(), std::chrono::microseconds(20000));
    EXPECT_NEAR(bdot.getMagneticMoment()[0], -gain * 10.0, 1e-6);
}

// A 10 Hz magnetometer read every 20 ms returns the same reading several times. Only reads at least
// one output period apart are new samples.
TEST(BDotTest, ReadsFasterThanTheMagnetometerOutputAreDropped) {
    BDot bdot;
    const double gain = 1.0;
    bdot.configure(gain, std::chrono::microseconds(100000));

    const std::size_t reads = fillWithRamp(bdot, 10.0, std::chrono::microseconds(0), std::chrono::microseconds(20000));

    EXPECT_EQ(reads, 21u);
    EXPECT_EQ(bdot.getSampleSpacing(), std::chrono::microseconds(100000));
    EXPECT_NEAR(bdot.getMagneticMoment()[0], -gain * 10.0, 1e-6);
}

// Sample times are full Fw::Time values: hours of uptime, or an epoch time base, exceed 2^32 microseconds.
TEST(BDotTest, TimestampsBeyond32BitMicroseconds) {
    BDot bdot;
    const double gain = 2.0;
    bdot.configure(gain, SAMPLING_PERIOD_US);

    const std::chrono::microseconds epoch_2026 = std::chrono::seconds(1798000000);
    fillWithRamp(bdot, 4.0, epoch_2026, std::chrono::microseconds(20000));

    EXPECT_EQ(bdot.getSampleSpacing(), std::chrono::microseconds(20000));
    EXPECT_NEAR(bdot.getMagneticMoment()[0], -gain * 4.0, 1e-6);
}

// A clock that steps backwards mid-set would make the spacing negative. The set starts over instead.
TEST(BDotTest, ClockSteppingBackwardsStartsANewSet) {
    BDot bdot;
    bdot.configure(1.0, SAMPLING_PERIOD_US);

    bdot.addSample({0.0, 0.0, 0.0}, std::chrono::microseconds(5000000));
    bdot.addSample({0.0, 0.0, 0.0}, std::chrono::microseconds(5020000));
    fillWithRamp(bdot, 10.0, std::chrono::microseconds(1000000), std::chrono::microseconds(20000));

    EXPECT_EQ(bdot.getSampleSpacing(), std::chrono::microseconds(20000));
    EXPECT_NEAR(bdot.getMagneticMoment()[0], -10.0, 1e-6);
}

TEST(BDotTest, IncompleteSetGivesZeroMoment) {
    BDot bdot;
    bdot.configure(1.0, SAMPLING_PERIOD_US);
    bdot.addSample({1.0, 2.0, 3.0}, std::chrono::microseconds(0));
    bdot.addSample({2.0, 3.0, 4.0}, std::chrono::microseconds(20000));

    const auto moment = bdot.getMagneticMoment();
    EXPECT_EQ(moment[0], 0.0);
    EXPECT_EQ(moment[1], 0.0);
    EXPECT_EQ(moment[2], 0.0);
}
