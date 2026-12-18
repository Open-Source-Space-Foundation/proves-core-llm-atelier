/*
 * Host half of the flight clock (clock_sim.c). It is built with the native
 * simulator runner, where the host libc is available.
 */
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>

static int clock_sim_fd = -1;

uint64_t clock_sim_host_open(const char* path) {
    uint64_t ms = 0;

    clock_sim_fd = open(path, O_RDWR | O_CREAT, 0600);
    if (clock_sim_fd < 0 || pread(clock_sim_fd, &ms, sizeof(ms), 0) != sizeof(ms)) {
        return 0;
    }
    return ms;
}

void clock_sim_host_publish(uint64_t ms) {
    if (clock_sim_fd >= 0) {
        (void)pwrite(clock_sim_fd, &ms, sizeof(ms), 0);
    }
}
