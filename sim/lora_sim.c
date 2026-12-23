/*
 * LoRa radio for native_sim, with its air on a pty (the `uart` it names in the devicetree), so a ground link model on
 * the host (the GDS itself when run-sil.sh runs with SIM_LINK=radio) talks to the flight software's own radio chain:
 * ComQueue, the downlinkDelay pacing, the framer and the LoRa component, as on orbit. It implements the four calls that
 * component makes.
 *
 * Downlink: lora_send() holds the modem for the frame's air time at the configured settings, as the radio does, then
 * writes the frame to the pty without the LoRa header (the station radio strips it). Uplink: bytes from the pty are cut
 * into TC frames by the length in each frame's header, the header is put back on, and each whole frame goes to the
 * receive callback, unless the radio could not have heard it. The radio is half duplex, so an uplink frame is lost when
 * its air time overlapped one of the radio's own transmissions, or when it ended while receive was not armed.
 *
 * Every frame sent is appended to lora_tx.log in the sim's working directory as "<uptime ms> <hex bytes>", so the
 * frames can be decoded like on-orbit captures. Every uplink frame gets a line in lora_rx.log:
 * "<uptime ms> <TC frame bytes> <received|collided|rx_off|oversize|partial> <first 40 bytes in hex, header excluded>".
 */
#define DT_DRV_COMPAT proves_lora_sim

#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/lora.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>

#define LORA_SIM_HEADER 4   /* LoRaConfig::HEADER: four zero bytes before every frame */
#define LORA_SIM_MAX 255    /* the SX1276's largest packet */
#define LORA_SIM_TX_KEPT 4  /* past transmissions an uplink frame is checked against */
#define LORA_SIM_GAP_MS 200 /* a partial frame idle this long is noise, and dropped */
#define LORA_SIM_POLL_MS 10 /* as often as the native pty driver polls its own receive */

void lora_sim_host_log(const char* path, const char* line, int len);

static const struct device* const lora_sim_air = DEVICE_DT_GET(DT_INST_PHANDLE(0, uart));

static struct lora_modem_config lora_sim_cfg = {.datarate = SF_8,
                                                .bandwidth = BW_125_KHZ,
                                                .coding_rate = CR_4_5,
                                                .preamble_len = 8};
static lora_recv_cb lora_sim_cb;
static void* lora_sim_user;
static K_MUTEX_DEFINE(lora_sim_lock);
static struct {
    int64_t start, end;
} lora_sim_tx[LORA_SIM_TX_KEPT] = {[0 ... LORA_SIM_TX_KEPT - 1] = {INT64_MIN, INT64_MIN}}; /* no transmission yet */
static unsigned lora_sim_tx_next;

/* Semtech's time-on-air formula, explicit header and CRC on. */
static uint32_t lora_sim_airtime_ms(uint32_t len) {
    uint32_t bw;
    switch (lora_sim_cfg.bandwidth) {
        case BW_250_KHZ:
            bw = 250000;
            break;
        case BW_500_KHZ:
            bw = 500000;
            break;
        default: /* the LoRa component allows only 125, 250 and 500 kHz */
            bw = 125000;
            break;
    }
    uint32_t sf = lora_sim_cfg.datarate;
    uint32_t cr = lora_sim_cfg.coding_rate; /* 1..4 for 4/5..4/8 */
    double tsym_ms = (double)(1u << sf) * 1000.0 / bw;
    int de = tsym_ms > 16.0 ? 1 : 0;
    double num = 8.0 * len - 4.0 * sf + 28 + 16;
    double den = 4.0 * (sf - 2 * de);
    int n = (int)((num > 0 ? (num + den - 1) / den : 0)) * (cr + 4);
    double payload_syms = 8 + (n > 0 ? n : 0);
    return (uint32_t)((lora_sim_cfg.preamble_len + 4.25 + payload_syms) * tsym_ms);
}

static int lora_sim_config(const struct device* dev, struct lora_modem_config* config) {
    ARG_UNUSED(dev);
    if (config != NULL) {
        k_mutex_lock(&lora_sim_lock, K_FOREVER);
        lora_sim_cfg = *config;
        k_mutex_unlock(&lora_sim_lock);
    }
    return 0;
}

static int lora_sim_send(const struct device* dev, uint8_t* data, uint32_t data_len) {
    ARG_UNUSED(dev);
    static char line[2 * LORA_SIM_MAX + 32];
    int n = snprintf(line, sizeof(line), "%lld ", (long long)k_uptime_get());

    for (uint32_t i = 0; i < data_len && n < (int)sizeof(line) - 3; i++) {
        n += snprintf(line + n, sizeof(line) - n, "%02x", data[i]);
    }
    line[n++] = '\n';
    lora_sim_host_log("lora_tx.log", line, n);

    k_mutex_lock(&lora_sim_lock, K_FOREVER);
    const int64_t start = k_uptime_get();
    const int64_t end = start + lora_sim_airtime_ms(data_len);
    lora_sim_tx[lora_sim_tx_next % LORA_SIM_TX_KEPT].start = start;
    lora_sim_tx[lora_sim_tx_next % LORA_SIM_TX_KEPT].end = end;
    lora_sim_tx_next++;
    k_mutex_unlock(&lora_sim_lock);

    k_sleep(K_MSEC(end - start));
    for (uint32_t i = LORA_SIM_HEADER; i < data_len; i++) {
        uart_poll_out(lora_sim_air, data[i]);
    }
    return 0;
}

static int lora_sim_recv_async(const struct device* dev, lora_recv_cb cb, void* user_data) {
    ARG_UNUSED(dev);
    k_mutex_lock(&lora_sim_lock, K_FOREVER);
    lora_sim_cb = cb;
    lora_sim_user = user_data;
    k_mutex_unlock(&lora_sim_lock);
    return 0;
}

static int lora_sim_test_cw(const struct device* dev, uint32_t frequency, int8_t tx_power, uint16_t duration) {
    ARG_UNUSED(dev);
    ARG_UNUSED(frequency);
    ARG_UNUSED(tx_power);
    ARG_UNUSED(duration);
    return 0;
}

static void lora_sim_rx_log(const char* fate, const uint8_t* tc, uint32_t len) {
    static char line[64 + 2 * 40];
    int n = snprintf(line, sizeof(line), "%lld %u %s ", (long long)k_uptime_get(), len, fate);
    for (uint32_t i = 0; i < len && i < 40; i++) {
        n += snprintf(line + n, sizeof(line) - n, "%02x", tc[i]);
    }
    line[n++] = '\n';
    lora_sim_host_log("lora_rx.log", line, n);
}

/* One whole uplink frame (header included) ended on air now: hand it to the receiver, or lose it. */
static void lora_sim_heard(uint8_t* frame, uint32_t len) {
    const char* fate = NULL;
    lora_recv_cb cb;
    void* user;

    k_mutex_lock(&lora_sim_lock, K_FOREVER);
    const int64_t end = k_uptime_get();
    const int64_t start = end - lora_sim_airtime_ms(len);
    cb = lora_sim_cb;
    user = lora_sim_user;
    for (unsigned i = 0; i < LORA_SIM_TX_KEPT; i++) {
        if (lora_sim_tx[i].end > start && lora_sim_tx[i].start < end) {
            fate = "collided";
        }
    }
    if (fate == NULL && cb == NULL) {
        fate = "rx_off";
    }
    k_mutex_unlock(&lora_sim_lock);

    lora_sim_rx_log(fate != NULL ? fate : "received", frame + LORA_SIM_HEADER, len - LORA_SIM_HEADER);
    if (fate == NULL) {
        cb(DEVICE_DT_INST_GET(0), frame, (uint16_t)len, -90, 10, user);
    }
}

static void lora_sim_rx_thread(void* a, void* b, void* c) {
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);
    static uint8_t frame[LORA_SIM_HEADER + LORA_SIM_MAX];
    uint32_t have = 0;
    int64_t last = 0;
    bool sliding = false; /* logs one oversize line per run of bytes slid past, not one per byte */
    unsigned char ch;

    memset(frame, 0, LORA_SIM_HEADER);
    while (true) {
        bool got = false;
        while (uart_poll_in(lora_sim_air, &ch) == 0) {
            got = true;
            frame[LORA_SIM_HEADER + have++] = ch;
            if (have >= 5) {
                /* TC frame: the 10-bit frame length field (length - 1) in header bytes 2..3 */
                uint8_t* tc = frame + LORA_SIM_HEADER;
                uint32_t want = (((uint32_t)(tc[2] & 0x03) << 8) | tc[3]) + 1;
                if (want < 5 || want > LORA_SIM_MAX - LORA_SIM_HEADER) {
                    if (!sliding && want > LORA_SIM_MAX - LORA_SIM_HEADER) {
                        lora_sim_rx_log("oversize", tc, have); /* a TC frame no LoRa packet holds */
                    }
                    sliding = true;
                    memmove(tc, tc + 1, --have); /* not a frame start: slide one byte */
                } else if (have == want) {
                    sliding = false;
                    lora_sim_heard(frame, LORA_SIM_HEADER + have);
                    have = 0;
                }
            }
        }
        if (got) {
            last = k_uptime_get();
        } else if (have > 0 && k_uptime_get() - last > LORA_SIM_GAP_MS) {
            lora_sim_rx_log("partial", frame + LORA_SIM_HEADER, have);
            have = 0;
            sliding = false;
        }
        k_sleep(K_MSEC(LORA_SIM_POLL_MS));
    }
}

K_THREAD_DEFINE(lora_sim_rx, 2048, lora_sim_rx_thread, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, 0);

static DEVICE_API(lora, lora_sim_api) = {
    .config = lora_sim_config,
    .send = lora_sim_send,
    .recv_async = lora_sim_recv_async,
    .test_cw = lora_sim_test_cw,
};

#define LORA_SIM_DEFINE(inst) \
    DEVICE_DT_INST_DEFINE(inst, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &lora_sim_api);

DT_INST_FOREACH_STATUS_OKAY(LORA_SIM_DEFINE)
