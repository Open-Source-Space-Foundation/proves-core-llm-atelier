/*
 * Host half of the LoRa radio (lora_sim.c): appends its log lines with the host libc, which only the runner links.
 * native_sim's nsi_host_open() takes no mode, so a file it creates gets whatever mode the stack held.
 */
#include <fcntl.h>
#include <unistd.h>

void lora_sim_host_log(const char* path, const char* line, int len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);

    if (fd >= 0) {
        (void)write(fd, line, len);
        (void)close(fd);
    }
}
