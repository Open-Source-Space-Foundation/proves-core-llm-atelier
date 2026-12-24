// ======================================================================
// \title  BDot.cpp
// \brief  cpp file for BDot implementation class
// ======================================================================

#include "BDot.hpp"

namespace Components {

namespace {
//! 5-point central difference weights, applied to B_0..B_4 and divided by 12 * 𝚫t
constexpr std::array<double, BDot::SAMPLING_SET_SIZE> STENCIL{1.0, -8.0, 0.0, 8.0, -1.0};
}  // namespace

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

BDot ::BDot() {}

BDot ::~BDot() {}

// ----------------------------------------------------------------------
//  public helper methods
// ----------------------------------------------------------------------

std::array<double, 3> BDot ::getMagneticMoment() const {
    std::array<double, 3> moment = this->computeBDot();
    for (double& axis : moment) {
        axis *= -this->m_gain;
    }
    return moment;
}

void BDot ::configure(double gain, std::chrono::microseconds min_sample_spacing) {
    this->m_gain = gain;
    this->m_min_sample_spacing = min_sample_spacing;
}

void BDot ::addSample(const std::array<double, 3>& magnetic_field, std::chrono::microseconds timestamp) {
    if (this->m_sample_count >= SAMPLING_SET_SIZE) {
        return;
    }
    if (this->m_sample_count > 0) {
        const std::chrono::microseconds since_last =
            timestamp - this->m_sampling_set[this->m_sample_count - 1].timestamp;
        if (since_last.count() <= 0) {
            this->emptySampleSet();
        } else if (since_last < this->m_min_sample_spacing) {
            return;
        }
    }
    this->m_sampling_set[this->m_sample_count] = {magnetic_field, timestamp};
    this->m_sample_count++;
}

bool BDot ::samplingComplete() const {
    return this->m_sample_count >= SAMPLING_SET_SIZE;
}

std::chrono::microseconds BDot ::getSampleSpacing() const {
    if (this->m_sample_count < 2) {
        return std::chrono::microseconds(0);
    }
    const std::chrono::microseconds span =
        this->m_sampling_set[this->m_sample_count - 1].timestamp - this->m_sampling_set[0].timestamp;
    return span / static_cast<std::chrono::microseconds::rep>(this->m_sample_count - 1);
}

void BDot ::emptySampleSet() {
    this->m_sample_count = 0;
}

// ----------------------------------------------------------------------
//  Private helper methods
// ----------------------------------------------------------------------

std::array<double, 3> BDot ::computeBDot() const {
    std::array<double, 3> b_dot{0.0, 0.0, 0.0};
    if (!this->samplingComplete()) {
        return b_dot;
    }
    const double dt_seconds = static_cast<double>(this->getSampleSpacing().count()) / 1e6;
    if (dt_seconds <= 0.0) {
        return b_dot;
    }

    for (std::size_t axis = 0; axis < b_dot.size(); axis++) {
        double weighted_sum = 0.0;
        for (std::size_t i = 0; i < SAMPLING_SET_SIZE; i++) {
            weighted_sum += STENCIL[i] * this->m_sampling_set[i].magnetic_field[axis];
        }
        b_dot[axis] = weighted_sum / (12.0 * dt_seconds);
    }
    return b_dot;
}

}  // namespace Components
