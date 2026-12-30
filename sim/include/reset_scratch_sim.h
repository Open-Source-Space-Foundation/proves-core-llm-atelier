/*
 * Shared host interface for the native_sim reset scratch register
 * (FatalHandler's persistent quick-fault counter).
 */
#ifndef SIM_RESET_SCRATCH_SIM_H
#define SIM_RESET_SCRATCH_SIM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t reset_scratch_sim_host_get(void);
void reset_scratch_sim_host_set(uint32_t value);

#ifdef __cplusplus
}
#endif

#endif /* SIM_RESET_SCRATCH_SIM_H */
