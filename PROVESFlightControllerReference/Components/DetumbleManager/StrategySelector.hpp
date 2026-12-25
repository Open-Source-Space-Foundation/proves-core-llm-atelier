// ======================================================================
// \title  StrategySelector.hpp
// \brief  hpp file for StrategySelector implementation class
// ======================================================================

#pragma once

#include <array>

namespace Components {

class StrategySelector {
  public:
    // ----------------------------------------------------------------------
    //  Public types
    // ----------------------------------------------------------------------

    //! Detumble strategies
    enum Strategy {
        IDLE = 0,        //<! Do not detumble
        BDOT = 1,        //<! Use B-Dot detumbling
        HYSTERESIS = 2,  //<! Use hysteresis detumbling
    };

  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct StrategySelector object
    StrategySelector();

    //! Destroy StrategySelector object
    ~StrategySelector();

  public:
    // ----------------------------------------------------------------------
    //  Public helper methods
    // ----------------------------------------------------------------------

    //! Determine detumble strategy based on angular velocity magnitude
    Strategy fromAngularVelocityMagnitude(
        double angular_velocity_magnitude_deg_sec  //!< Angular velocity magnitude in deg/s
    );

    //! Configure detumble strategy thresholds. Safe to call every cycle: it keeps the deadband state.
    void configure(double bdot_max_threshold,        //!< B-Dot maximum rotational threshold in deg/s
                   double deadband_upper_threshold,  //!< Upper deadband rotational threshold in deg/s
                   double deadband_lower_threshold   //!< Lower deadband rotational threshold in deg/s
    );

  private:
    // ----------------------------------------------------------------------
    //  Private members variables
    // ----------------------------------------------------------------------

    //! Which deadband edge the next decision compares against
    enum class Target {
        LOWER,  //!< Detumbling: keep going until the rate falls below the lower threshold
        UPPER,  //!< Holding: stay idle until the rate rises to the upper threshold
    };

    double m_bdot_max_threshold = 0.0;        //!< B-Dot maximum rotational threshold in deg/s
    double m_deadband_lower_threshold = 0.0;  //!< Lower deadband threshold in deg/s
    double m_deadband_upper_threshold = 0.0;  //!< Upper deadband threshold in deg/s

    Target m_target = Target::LOWER;  //!< Deadband edge for the next decision, kept across configure()
};

}  // namespace Components
