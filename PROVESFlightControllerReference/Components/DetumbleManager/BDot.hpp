// ======================================================================
// \title  BDot.hpp
// \brief  hpp file for BDot implementation class
// ======================================================================

#pragma once

#include <array>
#include <chrono>
#include <cstddef>

namespace Components {

class BDot {
  public:
    // ----------------------------------------------------------------------
    //  Public types
    // ----------------------------------------------------------------------

    //! Number of samples in a set, one per point of the derivative stencil
    static constexpr std::size_t SAMPLING_SET_SIZE = 5;

    //! Sample structure for magnetic field samples
    struct Sample {
        std::array<double, 3> magnetic_field;  //!< Magnetic field vector in gauss
        std::chrono::microseconds timestamp;   //!< Time the field was read
    };

  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct BDot object
    BDot();

    //! Destroy BDot object
    ~BDot();

  public:
    // ----------------------------------------------------------------------
    // Public helper methods
    // ----------------------------------------------------------------------

    // Compute the required magnetic moment to detumble the satellite.
    //
    // m = -k * Ḃ
    //
    // m is the magnetic moment in A⋅m²
    // k is a gain constant in A⋅m²⋅s/G
    // Ḃ is the time derivative of the magnetic field sample in gauss per second (G/s)
    std::array<double, 3> getMagneticMoment() const;

    //! Configure BDot parameters
    void configure(double gain,                                  //!< Gain constant
                   std::chrono::microseconds min_sample_spacing  //!< Magnetometer output period
    );

    //! Adds a magnetic field sample to the set.
    //!
    //! A sample read sooner than min_sample_spacing after the previous one is dropped, because the
    //! magnetometer has not produced a new reading yet. A sample older than the previous one starts
    //! a new set, because the clock went backwards.
    void addSample(const std::array<double, 3>& magnetic_field,  //!< Magnetic field vector in gauss
                   std::chrono::microseconds timestamp           //!< Time the field was read
    );

    //! Tells the caller if the sample set is full
    bool samplingComplete() const;

    //! Mean time between consecutive samples in the set, or zero with fewer than two samples
    std::chrono::microseconds getSampleSpacing() const;

    //! Empties the sample set
    void emptySampleSet();

  private:
    // ----------------------------------------------------------------------
    //  Private helper methods
    // ----------------------------------------------------------------------

    //! Estimates the time derivative of the magnetic field with the 5-point central difference
    //!
    //! Ḃ = (B_0 - 8B_1 + 8B_3 - B_4) / (12 * 𝚫t)
    //!
    //! B_i is the magnetic field vector at sample i
    //! 𝚫t is the measured mean spacing between samples in seconds
    std::array<double, 3> computeBDot() const;

  private:
    // ----------------------------------------------------------------------
    //  Private member variables
    // ----------------------------------------------------------------------

    double m_gain = 0.0;                                     //!< Gain constant
    std::chrono::microseconds m_min_sample_spacing{0};       //!< Magnetometer output period
    std::array<Sample, SAMPLING_SET_SIZE> m_sampling_set{};  //!< Set of samples used to compute BDot
    std::size_t m_sample_count = 0;                          //!< Number of samples in the set
};

}  // namespace Components
