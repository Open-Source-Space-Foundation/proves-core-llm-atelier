// ======================================================================
// \title  ResetScratch.hpp
// \brief  Platform abstraction for the warm-reboot-persistent scratch word
// ======================================================================

#ifndef Components_FatalHandler_ResetScratch_HPP
#define Components_FatalHandler_ResetScratch_HPP

#include <cstdint>

#if defined(CONFIG_SOC_SERIES_RP2350)
#include <hardware/structs/watchdog.h>
#elif defined(CONFIG_PROVES_RESET_SCRATCH_SIM)
#include <reset_scratch_sim.h>
#endif

namespace Components {

//! Read the persistent scratch word (RP2350 watchdog scratch[0] at 0x400D800C or native_sim env).
inline std::uint32_t resetScratchGet() {
#if defined(CONFIG_SOC_SERIES_RP2350)
    // Watchdog scratch 0: kept through SYSRESETREQ, cleared by power-on reset. Bootrom uses scratch 4..7.
    return watchdog_hw->scratch[0];
#elif defined(CONFIG_PROVES_RESET_SCRATCH_SIM)
    return reset_scratch_sim_host_get();
#else
    return 0;
#endif
}

//! Write the persistent scratch word. Caller must hold irq_lock when synchronizing across contexts.
inline void resetScratchSet(std::uint32_t value) {
#if defined(CONFIG_SOC_SERIES_RP2350)
    watchdog_hw->scratch[0] = value;
#elif defined(CONFIG_PROVES_RESET_SCRATCH_SIM)
    reset_scratch_sim_host_set(value);
#else
    (void)value;
#endif
}

}  // namespace Components

#endif  // Components_FatalHandler_ResetScratch_HPP
