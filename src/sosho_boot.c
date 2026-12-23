// Right half only. Flash access runs once after sampling, never from an input callback.
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/crc.h>
#include <zmk/workqueue.h>
#include <zmk/usb.h>
#include <string.h>
#include "sosho_boot.h"

struct saved_boot {
    uint32_t version;
    struct boot_record record;
    uint32_t crc;
};
BUILD_ASSERT(sizeof(struct saved_boot) <= SETTINGS_MAX_VAL_LEN);
static struct saved_boot history[BOOT_SLOTS];
static const char *const paths[BOOT_SLOTS] = {
    "soshoboot/0", "soshoboot/1", "soshoboot/2",
    "soshoboot/3", "soshoboot/4", "soshoboot/5"
};
static struct boot_state state = {
    .r = {.usb = BOOT_MISSING, .reason = BOOT_MISSING,
          .ms = {[0 ... BOOT_EVENT_COUNT - 1] = BOOT_MISSING}}
};
static struct k_spinlock lock;
static atomic_t finished;
static uint32_t save_status; // 0 observing, 1 saved, 2 save failed, 3 settings unavailable, 4 saving
static uint32_t previous;

// RAM only. No setting names, addresses or key values. Keep the flash record unchanged.
// [0] load, [1:3] LED wait end / sleeps, [3:7] first left and host CCC intervals,
// [7] completed scan count, [8:24] first four scans, [24:26] GATT entry per role.
// [37:43] split requested, matched, key characteristic, subscription ACK, L2, first press.
// [43:45] advertising clock barrier. The remaining output slots are filled at readout.
static uint32_t profile[PROFILE_WORDS+11+SPLIT_WORDS] = {
    [0 ... 6] = BOOT_MISSING, [8 ... PROFILE_WORDS+10+SPLIT_WORDS] = BOOT_MISSING
};
volatile uint32_t sosho_radio[16];
volatile uint32_t sosho_reject[6];
// Attempt ms, 1 - return code, directed acceptance, fallback ms, target type, other count.
volatile uint32_t sosho_guard[6];
// First four CRC errors and first two other rejections, in radio RTC ticks.
volatile uint32_t sosho_air[6];
volatile uint32_t sosho_nvs_steps;
volatile bool sosho_nvs_counting;
void sosho_probe(unsigned int index, uint32_t value) {
    if (index >= ARRAY_SIZE(profile) || atomic_get(&finished)) return;
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (!state.complete && profile[index] == BOOT_MISSING) profile[index] = value;
    k_spin_unlock(&lock, key);
}
bool sosho_scan_active(void) { return !atomic_get(&finished); }
void sosho_scan_log(uint32_t start, uint32_t end, uint32_t slots, uint32_t read_ms) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (!state.complete && profile[7]++ < 4) {
        uint32_t *p = &profile[8 + (profile[7]-1)*4];
        p[0] = start;
        p[1] = end;
        p[2] = slots;
        p[3] = read_ms;
    }
    k_spin_unlock(&lock, key);
}
uint32_t sosho_split_read(uint32_t *out) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    BUILD_ASSERT(SPLIT_WORDS == 8 + 1 + 6 + 6 + 6);
    memcpy(out, profile + PROFILE_WORDS + 11, 8 * sizeof(*out));
    out[8] = sosho_nvs_steps;
    for (unsigned i = 0; i < 6; ++i) out[9+i] = sosho_reject[i];
    for (unsigned i = 0; i < 6; ++i) out[15+i] = sosho_guard[i];
    for (unsigned i = 0; i < 6; ++i) out[21+i] = sosho_air[i];
    uint32_t seq = state.r.sequence;
    k_spin_unlock(&lock, key);
    return seq;
}
uint32_t sosho_profile_read(uint32_t *out, bool detail) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (detail) {
        memcpy(out, profile + PROFILE_WORDS, 11 * sizeof(*out));
        for (unsigned i = 0; i < 12; i++) out[11+i] = sosho_radio[i];
        // Bit 17 identifies the shared-filter fix, bit 18 an identity match.
        // Bits 19..31 count scans preserving a non-empty table before first acceptance.
        out[23] = (1U << 17) | (sosho_radio[12] << 18) | (sosho_radio[15] << 19);
        out[24] = state.r.ms[ADV_ON];
        out[25] = sosho_radio[13];
        out[26] = sosho_radio[14];
    } else {
        memcpy(out, profile, PROFILE_WORDS * sizeof(*out));
    }
    uint32_t seq = state.r.sequence;
    k_spin_unlock(&lock, key);
    return seq;
}
static uint32_t checksum(const struct saved_boot *b) {
    return crc32_ieee((const uint8_t *)b, offsetof(struct saved_boot, crc));
}

static int load_boot(const char *name, size_t len, settings_read_cb read_cb, void *arg) {
    if (!name || name[0] < '0' || name[0] >= '0'+BOOT_SLOTS || name[1] ||
        len != sizeof(struct saved_boot)) return 0;
    unsigned slot = name[0]-'0';
    struct saved_boot b;
    if (read_cb(arg, &b, sizeof(b)) != sizeof(b) || b.version != 1 ||
        checksum(&b) != b.crc || !b.record.sequence || b.record.sequence % BOOT_SLOTS != slot)
        return 0;
    k_spinlock_key_t key = k_spin_lock(&lock);
    history[slot] = b;
    if (b.record.sequence > previous) previous = b.record.sequence;
    k_spin_unlock(&lock, key);
    return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(sosho_boot_log, "soshoboot", NULL, load_boot, NULL, NULL);

static int early(void) {
    sosho_boot_mark(POST_START);
    return 0;
}
SYS_INIT(early, POST_KERNEL, 0);

void sosho_boot_mark(enum boot_event event) {
    if (atomic_get(&finished)) return;
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (!state.complete) boot_once(&state, event, k_uptime_get_32());
    k_spin_unlock(&lock, key);
}
void sosho_boot_link(struct bt_conn *conn) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (!state.complete) boot_link(&state, conn, k_uptime_get_32());
    k_spin_unlock(&lock, key);
}
void sosho_boot_disconnect(struct bt_conn *conn, uint8_t reason) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (!state.complete) boot_lost(&state, conn, reason);
    k_spin_unlock(&lock, key);
}
void sosho_boot_host(struct bt_conn *conn, enum boot_event event) {
    if (atomic_get(&finished)) return;
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (!state.complete) boot_host_event(&state, conn, event, k_uptime_get_32());
    k_spin_unlock(&lock, key);
}

static void finalize(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(save_boot, finalize);
static void later(void) {
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &save_boot, K_SECONDS(1));
}
void sosho_boot_settings(int rc) {
    sosho_boot_mark(SETTINGS_DONE);
    uint32_t usb = zmk_usb_is_powered();
    k_spinlock_key_t key = k_spin_lock(&lock);
    state.r.sequence = previous + 1;
    state.r.usb = usb;
    if (rc) save_status = 3;
    k_spin_unlock(&lock, key);
    later();
}
static void finalize(struct k_work *work) {
    ARG_UNUSED(work);
    k_spinlock_key_t key = k_spin_lock(&lock);
    uint32_t now = k_uptime_get_32();
    if (!boot_finished(&state, now)) {
        k_spin_unlock(&lock, key);
        later();
        return;
    }
    state.complete = true;
    sosho_radio[11] = 1;
    atomic_set(&finished, 1);
    state.r.elapsed = now;
    if (save_status == 3) {
        k_spin_unlock(&lock, key);
        return;
    }
    save_status = 4;
    struct saved_boot b = {.version=1, .record=state.r};
    k_spin_unlock(&lock, key);
    b.crc = checksum(&b);
    unsigned slot = b.record.sequence % BOOT_SLOTS;
    int rc = settings_save_one(paths[slot], &b, sizeof(b));
    key = k_spin_lock(&lock);
    save_status = rc ? 2 : 1;
    if (!rc) history[slot] = b;
    k_spin_unlock(&lock, key);
}

bool sosho_boot_read(unsigned age, struct boot_record *out, uint32_t *status) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    bool found = false;
    if (!age) {
        *out = state.r;
        if (!state.complete) out->elapsed = k_uptime_get_32();
        *status = save_status;
        found = true;
    } else if (age <= BOOT_SLOTS && state.r.sequence > age) {
        uint32_t seq = state.r.sequence - age;
        const struct saved_boot *b = &history[seq % BOOT_SLOTS];
        if (b->record.sequence == seq) {
            *out = b->record;
            *status = 1;
            found = true;
        }
    }
    k_spin_unlock(&lock, key);
    return found;
}
