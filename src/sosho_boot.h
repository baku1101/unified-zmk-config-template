#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Times are milliseconds since Zephyr's system clock started. Zero is valid.
#define BOOT_MISSING UINT32_MAX
#define BOOT_SLOTS 6
#define BOOT_WINDOW 60000
// One summary per saved boot. Each of the six settings carries its last ten
// generations, so we keep a longer window with no additional flash writes.
#define WAKE_DEPTH 10
struct wake_sample {
    uint32_t sequence;
    uint16_t flags, down, adv, link, ready, left;
};
enum wake_flag {
    WAKE_OFF = 1, WAKE_USB = 2, WAKE_DIRECT = 4, WAKE_HIT = 8,
    WAKE_FALLBACK = 16, WAKE_ERROR = 32, WAKE_DROP = 64, WAKE_SWITCH = 128,
    // bits 8..11 contain the profile number
    WAKE_CRC = 4096, WAKE_OTHER = 8192
};
static inline uint16_t wake_ms(uint32_t value) {
    return value < UINT16_MAX ? (uint16_t)value : UINT16_MAX;
}
uint32_t sosho_wake_read(unsigned group, struct wake_sample *out);
enum boot_event {
    POST_START, BT_BEGIN, BT_END, MAIN_ENTER, SETTINGS_DONE,
    LED_CHECK, LED_ON_FIRST, ADV_ON, SPLIT_SCAN, FIRST_LINK, HOST_LINK,
    HOST_SECURE, HID_READY, FIRST_DOWN, FIRST_TX, BOOT_EVENT_COUNT
};
struct boot_record {
    uint32_t sequence, usb, links, drops, reason, elapsed;
    uint32_t ms[BOOT_EVENT_COUNT];
};
struct boot_state {
    struct boot_record r;
    const void *host;
    bool complete;
};

static inline void boot_once(struct boot_state *s, enum boot_event event, uint32_t now) {
    if (s->r.ms[event] == BOOT_MISSING) s->r.ms[event] = now;
}

static inline void boot_link(struct boot_state *s, const void *host, uint32_t now) {
    s->host = host;
    s->r.links++;
    boot_once(s, FIRST_LINK, now);
    s->r.ms[HOST_LINK] = now;
    s->r.ms[HOST_SECURE] = s->r.ms[HID_READY] = s->r.ms[FIRST_TX] = BOOT_MISSING;
}
static inline void boot_lost(struct boot_state *s, const void *host, uint32_t reason) {
    if (s->host != host) return;
    s->host = NULL;
    s->r.drops++;
    s->r.reason = reason;
}
static inline void boot_host_event(struct boot_state *s, const void *host,
                                   enum boot_event event, uint32_t now) {
    if (!host || s->host != host) return;
    if (event == HID_READY || event == FIRST_TX) boot_once(s, HOST_SECURE, now);
    boot_once(s, event, now);
}
static inline bool boot_finished(const struct boot_state *s, uint32_t now) {
    return now >= BOOT_WINDOW ||
           (s->host && s->r.ms[HID_READY] != BOOT_MISSING &&
            s->r.ms[FIRST_TX] != BOOT_MISSING &&
            now - s->r.ms[HOST_LINK] >= 5000 && s->r.ms[LED_ON_FIRST] != BOOT_MISSING);
}

struct bt_conn;
bool sosho_trial_phy(struct bt_conn *conn);
bool sosho_arm_comparison(void);
#define LINK_WORDS 27
uint32_t sosho_links_read(uint32_t *out);
void sosho_boot_mark(enum boot_event event);
void sosho_boot_link(struct bt_conn *conn);
void sosho_boot_disconnect(struct bt_conn *conn, uint8_t reason);
void sosho_boot_host(struct bt_conn *conn, enum boot_event event);
void sosho_boot_check_hid(void);
void sosho_boot_settings(int rc);
#define PROFILE_WORDS 26
#define DETAIL_WORDS 27
#define SPLIT_WORDS 27
uint32_t sosho_split_read(uint32_t *out);
void sosho_probe(unsigned int index, uint32_t value);
bool sosho_scan_active(void);
void sosho_scan_log(uint32_t start, uint32_t end, uint32_t slots, uint32_t read_ms);
uint32_t sosho_profile_read(uint32_t *out, bool detail);
bool sosho_boot_read(unsigned age, struct boot_record *out, uint32_t *status);
