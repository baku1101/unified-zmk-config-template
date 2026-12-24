// Right half only. Flash access runs once after sampling, never from an input callback.
#include <zephyr/init.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/crc.h>
#include <zmk/workqueue.h>
#include <zmk/usb.h>
#include <zmk/ble.h>
#include <nrfx.h>
#include <string.h>
#include "sosho_boot.h"

struct legacy_boot {
    uint32_t version;
    struct boot_record record;
    uint32_t crc;
};
struct saved_boot {
    uint32_t version;
    struct boot_record record;
    struct wake_sample samples[WAKE_DEPTH];
    uint32_t crc;
};
BUILD_ASSERT(sizeof(struct wake_sample) == 16);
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
static bool from_off;
static unsigned initial_profile;

// No addresses or packet data. Keep three recent host links and the most
// recent collision in RAM, even when the startup observation window ends.
volatile uint32_t sosho_control[CONFIG_BT_MAX_CONN][3];
struct host_link {
    struct bt_conn *host;
    uint32_t start, end, ready, tx, rx, collision;
    uint16_t handle;
    uint8_t slot, reason;
};
static struct host_link recent[4];
static uint32_t link_count;
static int64_t trial_until;

// Optional, one use only. Never invoked by normal reads or boot.
bool sosho_arm_comparison(void) {
    if (!zmk_usb_is_powered() || zmk_ble_active_profile_index() != 0 ||
        zmk_ble_profile_is_open(1)) return false;
    k_spinlock_key_t key = k_spin_lock(&lock);
    trial_until = k_uptime_get() + 60000;
    k_spin_unlock(&lock, key);
    return true;
}
bool sosho_trial_phy(struct bt_conn *conn) {
    if (zmk_ble_active_profile_index() != 1 || !zmk_usb_is_powered() ||
        zmk_ble_profile_index(bt_conn_get_dst(conn)) != 1) return false;
    k_spinlock_key_t key = k_spin_lock(&lock);
    bool allow = k_uptime_get() < trial_until;
    trial_until = 0;
    k_spin_unlock(&lock, key);
    return allow;
}
static void read_control(struct host_link *r) {
    if (!r->host || r->handle >= CONFIG_BT_MAX_CONN) return;
    r->tx = sosho_control[r->handle][0];
    r->rx = sosho_control[r->handle][1];
    r->collision = sosho_control[r->handle][2];
}
uint32_t sosho_links_read(uint32_t *out) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    uint32_t seq = state.r.sequence;
    *out++ = k_uptime_get_32();
    *out++ = link_count;
    *out++ = zmk_ble_active_profile_index();
    BUILD_ASSERT(LINK_WORDS == 3 + 6 * ARRAY_SIZE(recent));
    for (unsigned i = 0; i < ARRAY_SIZE(recent); i++) {
        struct host_link r = recent[i];
        read_control(&r);
        *out++ = r.start;
        *out++ = r.end;
        *out++ = r.ready;
        *out++ = r.slot | ((uint32_t)r.reason << 8) | (r.collision << 16);
        *out++ = r.tx;
        *out++ = r.rx;
    }
    k_spin_unlock(&lock, key);
    return seq;
}

// OFF is sticky until acknowledged. Consume just that bit, before other
// reset-reason readers run. Neither bootloader GPREGRET register is used.
static int capture_off(void) {
    from_off = (NRF_POWER->RESETREAS & POWER_RESETREAS_OFF_Msk) != 0;
    if (from_off) NRF_POWER->RESETREAS = POWER_RESETREAS_OFF_Msk;
    return 0;
}
SYS_INIT(capture_off, PRE_KERNEL_1, 0);

// Detailed counters stay in RAM. No setting names, addresses or key values.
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
    if (!name || name[0] < '0' || name[0] >= '0'+BOOT_SLOTS || name[1]) return 0;
    unsigned slot = name[0]-'0';
    struct saved_boot b = {0};
    if (len == sizeof(struct legacy_boot)) {
        struct legacy_boot old;
        if (read_cb(arg, &old, len) != sizeof(old) || old.version != 1 ||
            crc32_ieee((const uint8_t *)&old, offsetof(struct legacy_boot, crc)) != old.crc)
            return 0;
        b.record = old.record;
    } else if (len != sizeof(b) || read_cb(arg, &b, len) != sizeof(b) ||
               b.version != 2 || checksum(&b) != b.crc) return 0;
    if (!b.record.sequence || b.record.sequence % BOOT_SLOTS != slot) return 0;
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
    uint16_t handle;
    if (bt_hci_get_conn_handle(conn, &handle)) handle = UINT16_MAX;
    uint8_t slot = zmk_ble_active_profile_index();
    k_spinlock_key_t key = k_spin_lock(&lock);
    uint32_t now = k_uptime_get_32();
    if (!state.complete) boot_link(&state, conn, now);
    recent[2] = recent[1];
    recent[1] = recent[0];
    recent[0] = (struct host_link){.host=conn, .handle=handle, .slot=slot, .start=now};
    link_count++;
    k_spin_unlock(&lock, key);
}
void sosho_boot_disconnect(struct bt_conn *conn, uint8_t reason) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    for (unsigned i = 0; i < 3; i++) {
        struct host_link *r = &recent[i];
        if (r->host != conn) continue;
        read_control(r);
        r->host = NULL;
        r->end = k_uptime_get_32();
        r->reason = reason;
        if (reason == 0x23 || reason == 0x2a) recent[3] = *r;
        break;
    }
    if (!state.complete) boot_lost(&state, conn, reason);
    k_spin_unlock(&lock, key);
}
void sosho_boot_host(struct bt_conn *conn, enum boot_event event) {
    if (event != HID_READY && atomic_get(&finished)) return;
    k_spinlock_key_t key = k_spin_lock(&lock);
    if (event == HID_READY && recent[0].host == conn && !recent[0].ready)
        recent[0].ready = k_uptime_get_32();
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
    initial_profile = zmk_ble_active_profile_index();
    k_spinlock_key_t key = k_spin_lock(&lock);
    state.r.sequence = previous + 1;
    state.r.usb = usb;
    if (rc) save_status = 3;
    k_spin_unlock(&lock, key);
    later();
}
static void finalize(struct k_work *work) {
    ARG_UNUSED(work);
    unsigned active = zmk_ble_active_profile_index();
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
    struct saved_boot b = {.version=2, .record=state.r};
    unsigned slot = b.record.sequence % BOOT_SLOTS;
    memcpy(b.samples + 1, history[slot].samples, (WAKE_DEPTH-1)*sizeof(b.samples[0]));
    uint32_t l = profile[40], secure = profile[41];
    b.samples[0] = (struct wake_sample){
        .sequence = b.record.sequence,
        .flags = (from_off ? WAKE_OFF : 0) | (b.record.usb ? WAKE_USB : 0) |
                 (sosho_guard[1] == 1 ? WAKE_DIRECT : 0) |
                 (sosho_guard[2] ? WAKE_HIT : 0) | (sosho_guard[3] ? WAKE_FALLBACK : 0) |
                 (sosho_guard[1] > 1 ? WAKE_ERROR : 0) |
                 (b.record.drops ? WAKE_DROP : 0) | (active != initial_profile ? WAKE_SWITCH : 0) |
                 ((initial_profile & 15U) << 8) | (sosho_radio[2] ? WAKE_CRC : 0) |
                 (sosho_reject[1] ? WAKE_OTHER : 0),
        .down = wake_ms(b.record.ms[FIRST_DOWN]), .adv = wake_ms(b.record.ms[ADV_ON]),
        .link = wake_ms(profile[36]),
        .ready = state.host ? wake_ms(b.record.ms[HID_READY]) : UINT16_MAX,
        .left = wake_ms(l > secure ? l : secure),
    };
    k_spin_unlock(&lock, key);
    b.crc = checksum(&b);
    int rc = settings_save_one(paths[slot], &b, sizeof(b));
    key = k_spin_lock(&lock);
    save_status = rc ? 2 : 1;
    if (!rc) history[slot] = b;
    k_spin_unlock(&lock, key);
}

// Page by sequence, including holes for legacy slots. The reader checks that
// the newest saved sequence stays the same between pages.
uint32_t sosho_wake_read(unsigned group, struct wake_sample *out) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    uint32_t newest = save_status == 1 ? state.r.sequence : previous;
    for (unsigned i = 0; i < BOOT_SLOTS; ++i) {
        out[i] = (struct wake_sample){0};
        if (group >= WAKE_DEPTH || newest <= group * BOOT_SLOTS + i) continue;
        uint32_t seq = newest - group * BOOT_SLOTS - i;
        const struct saved_boot *b = &history[seq % BOOT_SLOTS];
        for (unsigned j = 0; j < WAKE_DEPTH; j++) {
            if (b->samples[j].sequence == seq) {
                out[i] = b->samples[j];
                break;
            }
        }
    }
    k_spin_unlock(&lock, key);
    return newest;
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
