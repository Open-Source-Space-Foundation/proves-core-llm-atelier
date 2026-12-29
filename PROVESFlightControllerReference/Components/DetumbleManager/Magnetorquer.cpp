// ======================================================================
// \title  Magnetorquer.cpp
// \brief  cpp file for Magnetorquer implementation class
// ======================================================================

#include "Magnetorquer.hpp"

#include <algorithm>
#include <cmath>

namespace {
constexpr double PI = 3.14159265358979323846;
}

namespace Components {

// ----------------------------------------------------------------------
// Construction
// ----------------------------------------------------------------------

Magnetorquer ::Magnetorquer(double turns, double area, double voltage, double resistance, DirectionSign direction_sign)
    : m_turns(turns), m_area(area), m_voltage(voltage), m_resistance(resistance), m_direction_sign(direction_sign) {}

double Magnetorquer ::rectangleArea(double width, double length) {
    return width * length;
}

double Magnetorquer ::circleArea(double diameter) {
    return PI * std::pow(diameter / 2.0, 2.0);
}

// ----------------------------------------------------------------------
//  Public helper methods
// ----------------------------------------------------------------------

std::int8_t Magnetorquer ::magneticMomentToCurrent(double magnetic_moment_component) const {
    // Calculate target current
    double target_current = this->computeTargetCurrent(magnetic_moment_component);

    // Clamp current and scale to int8_t range
    double clampedCurrent = this->computeClampedCurrent(target_current);

    // Scale to int8_t
    std::int8_t scaledCurrent = this->scaled8BitCurrent(clampedCurrent);

    // Adjust sign so that a positive drive level always produces the same dipole / torque
    // direction, compensating for the opposite physical orientation of the "minus" coils.
    return this->m_direction_sign * scaledCurrent;
}

// ----------------------------------------------------------------------
//  Private helper methods
// ----------------------------------------------------------------------

double Magnetorquer ::computeTargetCurrent(double magnetic_moment_component) const {
    // Avoid division by zero
    if (this->m_turns == 0.0 || this->m_area == 0.0) {
        return 0.0;
    }

    // Calculate target current
    return magnetic_moment_component / (this->m_turns * this->m_area);
}

double Magnetorquer ::getMaxCoilCurrent() const {
    // Avoid division by zero
    if (this->m_resistance == 0.0) {
        return 0.0;
    }

    // Calculate maximum current
    return this->m_voltage / this->m_resistance;
}

double Magnetorquer ::computeClampedCurrent(double target_current) const {
    // Get maximum coil current
    double max_current = this->getMaxCoilCurrent();

    // Clamp to max current
    if (std::fabs(target_current) > max_current) {
        return (target_current > 0) ? max_current : -max_current;
    }

    return target_current;
}

std::int8_t Magnetorquer ::scaled8BitCurrent(double clampedCurrent) const {
    // Get maximum coil current
    double max_current = this->getMaxCoilCurrent();

    // Avoid division by zero
    if (max_current == 0.0) {
        return 0;
    }

    // Scale to int8_t range [-127, 127]
    return static_cast<std::int8_t>(std::round((clampedCurrent / max_current) * 127.0));
}

}  // namespace Components
