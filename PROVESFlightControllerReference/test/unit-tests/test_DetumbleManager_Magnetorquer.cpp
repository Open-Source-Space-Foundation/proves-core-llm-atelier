#include <gtest/gtest.h>

#include <cmath>

#include "PROVESFlightControllerReference/Components/DetumbleManager/Magnetorquer.hpp"

using Components::Magnetorquer;

namespace {
// A 10 cm x 20 cm rectangular coil, 100 turns, 5 V across 10 Ohms -> max current 0.5 A
const double kArea = Magnetorquer::rectangleArea(0.1, 0.2);
const Magnetorquer kCoil(100.0, kArea, 5.0, 10.0, Magnetorquer::POSITIVE);
}  // namespace

TEST(MagnetorquerTest, RectangularAreaCalculation) {
    // Area = 0.1 * 0.2 = 0.02 m^2
    // Max Current = 5.0 / 10.0 = 0.5 A
    // Target Dipole for Max Current = N * I * A = 100 * 0.5 * 0.02 = 1.0 A*m^2

    // Test 100% positive
    // Expected: 127
    EXPECT_EQ(kCoil.magneticMomentToCurrent(1.0), 127);

    // Test 50% positive
    // Target Dipole = 0.5 A*m^2 -> Current = 0.25 A -> 50% of max -> ~64
    EXPECT_NEAR(kCoil.magneticMomentToCurrent(0.5), 64, 1);

    // Test 100% negative
    EXPECT_EQ(kCoil.magneticMomentToCurrent(-1.0), -127);
}

TEST(MagnetorquerTest, CircularAreaCalculation) {
    const Magnetorquer circular(100.0, Magnetorquer::circleArea(0.2), 5.0, 10.0, Magnetorquer::POSITIVE);
    // Area = pi * 0.1^2 = 0.0314159... m^2
    // Max Current = 0.5 A
    // Max Dipole = 100 * 0.5 * 0.0314159 = 1.570795

    EXPECT_EQ(circular.magneticMomentToCurrent(1.570795), 127);
    EXPECT_NEAR(circular.magneticMomentToCurrent(1.570795 / 2.0), 64, 1);
}

TEST(MagnetorquerTest, Clamping) {
    // Max Dipole is 1.0 (from Rectangular setup)
    // Request 2.0
    EXPECT_EQ(kCoil.magneticMomentToCurrent(2.0), 127);
    EXPECT_EQ(kCoil.magneticMomentToCurrent(-2.0), -127);
}

TEST(MagnetorquerTest, DirectionSign) {
    const Magnetorquer minus(100.0, kArea, 5.0, 10.0, Magnetorquer::NEGATIVE);
    // Request positive dipole -> should result in negative drive value because of sign flip
    // Max Dipole 1.0 -> Current 0.5A -> Scaled 127 -> * -1 -> -127
    EXPECT_EQ(minus.magneticMomentToCurrent(1.0), -127);
}

TEST(MagnetorquerTest, ZeroResistance) {
    const Magnetorquer coil(100.0, kArea, 5.0, 0.0, Magnetorquer::POSITIVE);
    // Max current calculation should handle div by zero (return 0.0)
    EXPECT_EQ(coil.magneticMomentToCurrent(1.0), 0);
}

TEST(MagnetorquerTest, ZeroTurns) {
    const Magnetorquer coil(0.0, kArea, 5.0, 10.0, Magnetorquer::POSITIVE);
    // computeTargetCurrent: if turns == 0, return 0.0.
    EXPECT_EQ(coil.magneticMomentToCurrent(1.0), 0);
}

TEST(MagnetorquerTest, ZeroArea) {
    const Magnetorquer coil(100.0, Magnetorquer::rectangleArea(0.0, 0.2), 5.0, 10.0, Magnetorquer::POSITIVE);
    // computeTargetCurrent: if area == 0, return 0.0.
    EXPECT_EQ(coil.magneticMomentToCurrent(1.0), 0);
}
