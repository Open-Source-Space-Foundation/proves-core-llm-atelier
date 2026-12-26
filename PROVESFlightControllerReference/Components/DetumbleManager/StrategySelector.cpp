// ======================================================================
// \title  StrategySelector.cpp
// \brief  cpp file for StrategySelector implementation class
// ======================================================================

#include "StrategySelector.hpp"

namespace Components {
// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

StrategySelector ::StrategySelector() {}

StrategySelector ::~StrategySelector() {}

// ----------------------------------------------------------------------
//  Public helper methods
// ----------------------------------------------------------------------

StrategySelector::Strategy StrategySelector ::fromAngularVelocityMagnitude(double angular_velocity_magnitude_deg_sec) {
    // If below lower deadband threshold, don't detumble
    if (angular_velocity_magnitude_deg_sec < this->m_deadband_lower_threshold) {
        // Hold until the rate rises to the upper deadband threshold
        this->m_target = Target::UPPER;

        // Return decision
        return IDLE;
    }

    // If above B-Dot maximum threshold, use hysteresis detumble
    if (angular_velocity_magnitude_deg_sec >= this->m_bdot_max_threshold) {
        // Return decision
        return HYSTERESIS;
    }

    // If within B-Dot effective range and above target, use B-Dot detumble
    const double target_deg_sec =
        this->m_target == Target::UPPER ? this->m_deadband_upper_threshold : this->m_deadband_lower_threshold;
    if (angular_velocity_magnitude_deg_sec >= target_deg_sec) {
        // Detumble until the rate falls below the lower deadband threshold
        this->m_target = Target::LOWER;

        // Return decision
        return BDOT;
    }

    // We are within the deadband hold state, don't detumble
    return IDLE;
}

void StrategySelector ::configure(double bdot_max_threshold,
                                  double deadband_upper_threshold,
                                  double deadband_lower_threshold) {
    this->m_bdot_max_threshold = bdot_max_threshold;
    this->m_deadband_upper_threshold = deadband_upper_threshold;
    this->m_deadband_lower_threshold = deadband_lower_threshold;
}

}  // namespace Components
