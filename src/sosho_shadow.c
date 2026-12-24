// Only linked on the central half. All statistics are volatile.
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zmk/keymap.h>
#include <zmk/workqueue.h>
#include <zmk/studio/custom.h>
#include <cormoran/runtime_combo/runtime_combo.h>
#include <pb_encode.h>
#include "sosho_watch.h"
#include "sosho_boot.h"
#include "sosho_shadow.h"

static struct learner model;
static atomic_t drops;
static atomic_val_t seen_drops;
static bool initialized;
K_MSGQ_DEFINE(samples, sizeof(struct sample), 48, 4);
K_MUTEX_DEFINE(stats_lock);

static void load_pairs(void) {
    struct zmk_runtime_combo_global_settings global = {0};
    zmk_runtime_combo_read_global_settings(&global);
    for (uint32_t i = 0; i < zmk_runtime_combo_max_count(); i++) {
        struct zmk_runtime_combo_config c;
        if (zmk_runtime_combo_read(i, &c) < 0 || !c.enabled || c.key_position_len != 2)
            continue;
        uint16_t ms = c.timeout_ms ? c.timeout_ms : global.timeout_ms;
        if (!ms || (uint32_t)c.key_positions[0] >= POSITIONS ||
            (uint32_t)c.key_positions[1] >= POSITIONS || model.pairs == MAX_PAIRS) {
            model.skipped++;
            continue;
        }
        model.combo[model.pairs++] = (struct pair){c.layer_mask, ms,
                                                   c.key_positions[0], c.key_positions[1]};
    }
}

static void drain(struct k_work *work) {
    ARG_UNUSED(work);
    k_mutex_lock(&stats_lock, K_FOREVER);
    // Read the saved combination definitions once, after settings_load, off the input path.
    if (!initialized) { load_pairs(); initialized = true; }
    struct sample e;
    for (unsigned n = 0; n < 32 && !k_msgq_get(&samples, &e, K_NO_WAIT); n++) {
        if (seen_drops != atomic_get(&drops)) {
            seen_drops = atomic_get(&drops);
            memset(&model.keys, 0, sizeof(model.keys));
            k_msgq_purge(&samples);
            break;
        }
        observe(&model, e);
    }
    k_mutex_unlock(&stats_lock);
    if (k_msgq_num_used_get(&samples)) k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), work);
}
static K_WORK_DEFINE(consume, drain);

static void offer(struct sample e) {
    if (k_msgq_put(&samples, &e, K_NO_WAIT)) atomic_inc(&drops);
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &consume);
}

void sosho_position(uint32_t pos, bool down, uint32_t at) {
    if (down && pos < POSITIONS) sosho_boot_mark(FIRST_DOWN);
    if (pos < POSITIONS)
        offer((struct sample){.at=at, .kind=down ? RAW_DOWN : RAW_UP, .pos=pos,
                              .layer=down ? zmk_keymap_highest_layer_active() : 0});
}

void sosho_erase(uint32_t at) { offer((struct sample){.at=at, .kind=ERASE}); }

void sosho_decision(uint32_t pos, uint32_t at, uint32_t duration, uint16_t term,
                    bool layer, bool modifier, bool thumbs, bool held, bool forced) {
    if (pos >= POSITIONS || duration > UINT16_MAX) return;
    offer((struct sample){.at=at, .pos=pos, .elapsed=duration, .term=thumbs ? 135 : term,
                          .kind=thumbs ? THUMBS : layer ? LAYER_TAP : modifier ? MOD_TAP : OTHER_TAP,
                          .flags=(held ? HELD : 0) | (forced ? FORCED : 0)});
}

// A snapshot has no individual events or timestamps. Page 0 freezes all aggregate
// counters together. Subsequent pages must reference that same generation.
static struct rule frozen[MAX_RULES];
static uint8_t row_count;
static uint32_t generation;
static uint8_t payload[128];
static size_t used;
static void word(uint32_t n) { sys_put_le32(n, payload + used); used += 4; }
static bool encode_page(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
    ARG_UNUSED(arg);
    return pb_encode_tag_for_field(stream, field) && pb_encode_string(stream, payload, used);
}

static struct zmk_rpc_custom_subsystem_meta meta = {.security = ZMK_STUDIO_RPC_HANDLER_SECURED};
ZMK_RPC_CUSTOM_SUBSYSTEM(sosho__shadow, &meta, read_shadow);

static bool read_shadow(const zmk_custom_CallRequest *req, pb_callback_t *res) {
    if (req->payload.size != 5) return false;
    uint8_t page = req->payload.bytes[0];
    used = 0;
    word(1); // format version
    if (page == 252 && sys_get_le32(req->payload.bytes + 1) == 0x425431U) {
        word(0x425431U); word(page); word(sosho_arm_comparison() ? 1 : 0);
    } else if (page == 251 && !sys_get_le32(req->payload.bytes + 1)) {
        BUILD_ASSERT((5 + LINK_WORDS) * 4 <= sizeof(payload));
        uint32_t values[LINK_WORDS];
        word(0); word(page); word(0x4C4B01); word(sosho_links_read(values));
        for (unsigned i = 0; i < LINK_WORDS; i++) word(values[i]);
    } else if (page == 250) {
        uint32_t part = sys_get_le32(req->payload.bytes + 1);
        if (!part || part > WAKE_DEPTH) return false;
        BUILD_ASSERT((5 + 4 * BOOT_SLOTS) * 4 <= sizeof(payload));
        struct wake_sample rows[BOOT_SLOTS];
        word(part); word(page); word(0x574101); word(sosho_wake_read(part - 1, rows));
        for (unsigned i = 0; i < BOOT_SLOTS; i++) {
            const struct wake_sample *r = &rows[i];
            word(r->sequence);
            word(r->flags | ((uint32_t)r->down << 16));
            word(r->adv | ((uint32_t)r->link << 16));
            word(r->ready | ((uint32_t)r->left << 16));
        }
    } else if (page == 249 && !sys_get_le32(req->payload.bytes + 1)) {
        BUILD_ASSERT((5 + SPLIT_WORDS) * 4 <= sizeof(payload));
        uint32_t values[SPLIT_WORDS];
        word(0); word(page); word(0x505201); word(sosho_split_read(values));
        for (unsigned i = 0; i < SPLIT_WORDS; i++) word(values[i]);
    } else if ((page == 247 || page == 248) && !sys_get_le32(req->payload.bytes + 1)) {
        BUILD_ASSERT((5 + DETAIL_WORDS) * 4 <= sizeof(payload));
        BUILD_ASSERT(DETAIL_WORDS >= PROFILE_WORDS);
        uint32_t values[DETAIL_WORDS];
        word(0); word(page); word(0x505201); word(sosho_profile_read(values, page == 248));
        for (unsigned i = 0; i < (page == 248 ? DETAIL_WORDS : PROFILE_WORDS); i++) word(values[i]);
    } else if (page >= 240 && page <= 240 + BOOT_SLOTS && !sys_get_le32(req->payload.bytes + 1)) {
        struct boot_record r;
        uint32_t status;
        BUILD_ASSERT((11 + BOOT_EVENT_COUNT) * 4 <= sizeof(payload));
        word(0); word(page); word(page == 240 ? 0x425409 : 0x425401);
        if (sosho_boot_read(page - 240, &r, &status)) {
            word(r.sequence); word(status); word(r.usb); word(r.links);
            word(r.drops); word(r.reason); word(r.elapsed);
            for (unsigned i = 0; i < BOOT_EVENT_COUNT; i++) word(r.ms[i]);
        }
    } else if (!page) {
        if (k_mutex_lock(&stats_lock, K_MSEC(80))) return false;
        word(++generation); word(0); word(model.count);
        word(model.presses); word(model.intervals); word(model.overlaps);
        word(model.fast16); word(model.slow16); word(atomic_get(&drops));
        word(model.skipped); word(model.pairs); word(k_uptime_get_32() / 1000);
        row_count = model.count;
        memcpy(frozen, model.rules, sizeof(frozen));
        k_mutex_unlock(&stats_lock);
    } else {
        if (page > row_count || sys_get_le32(req->payload.bytes + 1) != generation) return false;
        const struct rule *r = &frozen[page - 1];
        word(generation); word(page); word(r->kind); word(r->pos); word(r->partner); word(r->term);
        word(r->seen); word(r->eligible); word(r->positive); word(r->erased); word(r->retried);
        word(r->excluded); word(r->avg16); word(r->weight); word(r->evidence); word(suggestion(r));
        word(choices(r));
        for (unsigned i = 0; i < choices(r); i++) { word(r->changed[i]); word(r->helps[i]); }
    }
    res->funcs.encode = encode_page;
    res->arg = NULL;
    return true;
}
