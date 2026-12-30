/*
 * Host half of the reset scratch word (FatalHandler's fault reboot count). The
 * RP2350 keeps it in a watchdog scratch register, which survives a warm reboot
 * but not a power cycle. native_sim reboots by re-executing the process with
 * the same environment, so an environment variable does the same: it survives
 * sys_reboot() and is gone when the sim is killed and started again.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "include/reset_scratch_sim.h"

#define RESET_SCRATCH_ENV "PROVES_SIM_RESET_SCRATCH"

uint32_t reset_scratch_sim_host_get(void) {
    const char* value = getenv(RESET_SCRATCH_ENV);
    return (value == NULL) ? 0 : (uint32_t)strtoul(value, NULL, 0);
}

void reset_scratch_sim_host_set(uint32_t value) {
    char text[16];
    (void)snprintf(text, sizeof(text), "%u", (unsigned int)value);
    (void)setenv(RESET_SCRATCH_ENV, text, 1);
}
