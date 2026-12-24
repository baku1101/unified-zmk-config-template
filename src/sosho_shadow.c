// Only linked on the central half. Persist aggregates through the ZMK settings backend.
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zmk/events/activity_state_changed.h>
#include "sosho_store.h"
#include <zephyr/sys/byteorder.h>
#include <zmk/keymap.h>
#include <zmk/usb.h>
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

// One atomic word per rule. Input code never locks the model or touches flash.
// Clip to supported 10-bit base terms, 6-bit positions, 3-bit kind and 5-bit code.
static atomic_t published[MAX_RULES];
static uint32_t pending_policy[MAX_RULES];
static uint32_t rule_key(unsigned kind,unsigned a,unsigned b,unsigned term) {
    return (kind-LAYER_TAP+1U)<<22 | (a<<16) | ((b&63U)<<10) | term;
}
static void publish_policy(void) {
    for (unsigned i=0;i<MAX_RULES;i++) {
        const struct rule *r=&model.rules[i];
        uint32_t value=0;
        if (!model.paused && i<model.count && adjustable(r) && policy_code(&r->eval))
            value=rule_key(r->kind,r->pos,r->partner,r->term) | ((uint32_t)policy_code(&r->eval)<<25);
        atomic_set(&published[i],value);
    }
}
uint8_t sosho_timing(uint32_t pos,int base,bool layer,bool modifier,bool thumbs) {
    if (pos>=POSITIONS || base<1 || base>1000) return 0;
    unsigned kind=thumbs?THUMBS:layer?LAYER_TAP:modifier?MOD_TAP:OTHER_TAP;
    uint32_t key=rule_key(kind,pos,thumbs?41:NO_KEY,base);
    for (unsigned i=0;i<MAX_RULES;i++) {
        uint32_t v=(uint32_t)atomic_get(&published[i]);
        if ((v&0x1ffffffU)==key) return v>>25;
    }
    return 0;
}
void sosho_combo_begin(void) {
    for (unsigned i=0;i<MAX_RULES;i++) pending_policy[i]=(uint32_t)atomic_get(&published[i]);
}
uint16_t sosho_combo_timeout(uint32_t a,uint32_t b,uint16_t base) {
    if (a>=POSITIONS || b>=POSITIONS || base<20 || base>500) return base;
    uint32_t key=rule_key(COMBO,a,b,base);
    for (unsigned i=0;i<MAX_RULES;i++) {
        uint32_t v=pending_policy[i];
        if ((v&0x1ffffffU)==key) return base+sosho_shift(v>>25);
    }
    return base;
}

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

// Boot loads both banks into static storage in arbitrary settings order. The same
// buffers become staging space after commit. Nothing from the input queue is saved.
BUILD_ASSERT(PAGE_BYTES <= SETTINGS_MAX_VAL_LEN && HEADER_BYTES <= SETTINGS_MAX_VAL_LEN);
static struct checkpoint banks[2];
static int active_bank = -1;
static uint32_t sequence, saved_presses, invalid_banks, save_error;
static bool restored;
static atomic_t ready;
static uint32_t edits;
static struct save_clock clock_state;
K_MUTEX_DEFINE(save_lock);

static void drain(struct k_work *work);
static K_WORK_DEFINE(consume, drain);
static void save_worker(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(auto_save, save_worker);

static int load_entry(const char *name, size_t len, settings_read_cb read_cb, void *arg) {
    if (atomic_get(&ready) || !name || strlen(name) != 2 ||
        (name[0] != 'a' && name[0] != 'b')) return 0;
    struct checkpoint *b = &banks[name[0] - 'a'];
    if (name[1] == 'h') {
        if (len != HEADER_BYTES || read_cb(arg, b->header, len) != HEADER_BYTES) {
            memset(b->header, 0, HEADER_BYTES);
            invalid_banks++;
        }
    } else if (name[1] >= '0' && name[1] < '0' + PAGES && (len == PAGE_BYTES || len == 220)) {
        unsigned page = name[1] - '0';
        if (read_cb(arg, b->pages[page], len) == (int)len) {
            b->received |= 1U << page;
            if (len==220) b->legacy |= 1U << page;
        }
    }
    return 0; // A bad learning record must never stop unrelated settings loading.
}

static int restore_learning(void) {
    if (atomic_get(&ready)) return 0;
    k_mutex_lock(&stats_lock, K_FOREVER);
    active_bank = pick_checkpoint(banks);
    for (int i = 0; i < 2; ++i)
        if (i != active_bank && (banks[i].header[0] || banks[i].received) && !good_checkpoint(&banks[i]))
            invalid_banks++;
    if (active_bank >= 0) {
        restore_stats(&model, &banks[active_bank]);
        sequence = get32(banks[active_bank].header + 8);
        saved_presses = model.presses;
        restored = true;
    }
    publish_policy();
    atomic_set(&ready, 1);
    k_mutex_unlock(&stats_lock);
    if (k_msgq_num_used_get(&samples))
        k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &consume);
    return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(sosho_learning, "sosholrn", NULL, load_entry, restore_learning, NULL);

static void schedule_checkpoint(void) {
    int64_t delay = save_delay(&clock_state, k_uptime_get());
    if (delay >= 0)
        k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &auto_save, K_MSEC(delay));
}

static void process_samples(unsigned limit) {
    if (!initialized) { load_pairs(); initialized = true; }
    struct sample e;
    while (limit-- && !k_msgq_get(&samples, &e, K_NO_WAIT)) {
        if (seen_drops != atomic_get(&drops)) {
            seen_drops = atomic_get(&drops);
            memset(&model.keys, 0, sizeof(model.keys));
            k_msgq_purge(&samples);
            break;
        }
        observe(&model, e);
        if(model.republish) { publish_policy(); model.republish=false; }
        if (e.kind != RAW_UP) {
            edits++;
            changed_at(&clock_state, k_uptime_get());
        }
    }
}

static void drain(struct k_work *work) {
    if (!atomic_get(&ready)) return;
    k_mutex_lock(&stats_lock, K_FOREVER);
    bool was_dirty = clock_state.dirty;
    process_samples(32);
    if (!was_dirty) schedule_checkpoint();
    k_mutex_unlock(&stats_lock);
    if (k_msgq_num_used_get(&samples)) k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), work);
}

// Only the low-priority worker or an orderly shutdown enters this path. In
// particular, neither an ordinary key event nor a viewer request writes flash.
static void checkpoint_learning(bool shutdown) {
    if (!atomic_get(&ready) || k_is_in_isr()) return;
    k_mutex_lock(&save_lock, K_FOREVER);
    k_mutex_lock(&stats_lock, K_FOREVER);
    process_samples(k_msgq_num_used_get(&samples));
    if (clock_state.dirty && (shutdown || save_delay(&clock_state, k_uptime_get()) == 0)) {
        int target = active_bank == 0 ? 1 : 0;
        uint32_t snapshot_edits = edits;
        pack_stats(&banks[target], &model, sequence + 1);
        k_mutex_unlock(&stats_lock);
        int rc = write_checkpoint(&banks[target], target, settings_save_one);
        k_mutex_lock(&stats_lock, K_FOREVER);
        if (rc == 0) {
            active_bank = target;
            sequence++;
            saved_presses = get32(banks[target].header + 12);
            clock_state.dirty = edits != snapshot_edits;
            clock_state.written = true;
            clock_state.saved = k_uptime_get();
            clock_state.retry = 0;
            save_error = 0;
        } else {
            save_error = (uint32_t)(rc < 0 ? -rc : rc);
            clock_state.retry = k_uptime_get() + SAVE_RETRY_MS;
        }
    }
    schedule_checkpoint();
    k_mutex_unlock(&stats_lock);
    k_mutex_unlock(&save_lock);
}

static void save_worker(struct k_work *work) {
    ARG_UNUSED(work);
    checkpoint_learning(false);
}

void sosho_before_restart(void) { checkpoint_learning(true); }

static int on_activity(const zmk_event_t *eh) {
    const struct zmk_activity_state_changed *ev = as_zmk_activity_state_changed(eh);
    if (ev && ev->state == ZMK_ACTIVITY_SLEEP) checkpoint_learning(true);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(sosho_save, on_activity);
ZMK_SUBSCRIPTION(sosho_save, zmk_activity_state_changed);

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
                    bool layer, bool modifier, bool thumbs, bool held, bool forced, uint8_t code) {
    if (pos >= POSITIONS || duration > UINT16_MAX) return;
    offer((struct sample){.at=at, .pos=pos, .elapsed=duration, .term=thumbs ? 135 : term,
                          .kind=thumbs ? THUMBS : layer ? LAYER_TAP : modifier ? MOD_TAP : OTHER_TAP,
                          .layer=code,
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
        word(sequence); word(restored); word(saved_presses); word(clock_state.dirty);
        word(save_error); word(invalid_banks);
        word(0x414401); word(model.paused);
        row_count = model.count;
        memcpy(frozen, model.rules, sizeof(frozen));
        k_mutex_unlock(&stats_lock);
    } else if (page == 253 && zmk_usb_is_powered()) {
        uint32_t command=sys_get_le32(req->payload.bytes+1);
        if ((command!=0x414400 && command!=0x414401) || !atomic_get(&ready) ||
            k_mutex_lock(&stats_lock,K_MSEC(80))) return false;
        bool pause=command==0x414400;
        if (model.paused!=pause) {
            model.paused=pause;
            for(unsigned i=0;i<model.count;i++){
                struct rule *r=&model.rules[i];
                reset_window(r);
                r->eval.delta=r->eval.grace=r->eval.previous=r->eval.previous_grace=0;
                r->eval.testing=r->eval.cooldown=r->eval.result=0;
                r->eval.before=r->eval.before_repairs=r->eval.after=r->eval.after_repairs=0;
            }
            model.keys.last.valid=model.keys.undo.valid=false;
            publish_policy(); edits++; changed_at(&clock_state,k_uptime_get());
        }
        k_mutex_unlock(&stats_lock);
        checkpoint_learning(true);
        word(command); word(page); word(save_error);
    } else if (page>64 && page<=64+MAX_RULES) {
        unsigned row=page-65;
        if (row>=row_count || sys_get_le32(req->payload.bytes+1)!=generation) return false;
        const struct rule *r=&frozen[row];
        const struct evaluation *e=&r->eval;
        word(generation); word(page); word(adjustable(r));
        word(r->term+e->delta); word(10+e->grace);
        word(e->n); word(e->repairs); word(e->trials); word(e->reversions);
        word(e->testing); word(e->cooldown); word(e->result);
        word(e->before); word(e->before_repairs);
        word(e->testing?e->n:e->after); word(e->testing?e->repairs:e->after_repairs);
        word(r->term+e->previous); word(10+e->previous_grace);
        for(unsigned i=0;i<4;i++){word(e->changed[i]);word(e->helps[i]);}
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
