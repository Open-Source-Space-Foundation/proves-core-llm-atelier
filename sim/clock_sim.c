/*
 * Flight clock. Publishes the flight time this run directory has lived, in
 * milliseconds, as one little-endian uint64 in flight_clock.bin. A test that
 * sleeps "30 s" means 30 s of flight time, and the sim can run faster than
 * real time or fall behind the speed it was asked for, so the tests wait on
 * this clock instead of the wall clock. The count carries on across reboots
 * and power cuts, because each boot starts from the value in the file.
 */
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#define CLOCK_SIM_PERIOD_MS 10

uint64_t clock_sim_host_open(const char* path);
void clock_sim_host_publish(uint64_t ms);

static uint64_t clock_sim_base_ms;
static struct k_timer clock_sim_timer;

static void clock_sim_tick(struct k_timer* timer) {
    ARG_UNUSED(timer);
    clock_sim_host_publish(clock_sim_base_ms + (uint64_t)k_uptime_get());
}

static int clock_sim_init(void) {
    clock_sim_base_ms = clock_sim_host_open("flight_clock.bin");
    k_timer_init(&clock_sim_timer, clock_sim_tick, NULL);
    k_timer_start(&clock_sim_timer, K_MSEC(CLOCK_SIM_PERIOD_MS), K_MSEC(CLOCK_SIM_PERIOD_MS));
    return 0;
}

SYS_INIT(clock_sim_init, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);
