// Timing learner. No ZMK calls or keycodes in the learning engine.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

enum shadow_kind { RAW_DOWN = 1, RAW_UP, ERASE, LAYER_TAP, MOD_TAP, THUMBS, COMBO, OTHER_TAP };
enum { POSITIONS = 44, MAX_RULES = 24, MAX_PAIRS = 12, CHOICES = 7, NO_KEY = 255 };
struct sample {
    uint32_t at;
    uint16_t elapsed, term;
    uint8_t kind, pos, layer, flags;
};
enum { HELD = 1, FORCED = 2 };
// Candidate counts for one stable period, separate from the short moving window.
// Each trial freezes its baseline; completed comparisons survive later observations.
struct evaluation {
    uint16_t n, repairs, changed[4], helps[4];
    uint16_t before, before_repairs, after, after_repairs, trials, reversions;
    int8_t delta, grace, previous, previous_grace;
    uint8_t testing, cooldown, result, reserved;
};
struct rule {
    uint8_t kind, pos, partner;
    uint16_t term;
    uint32_t seen, eligible, positive, erased, retried, excluded;
    uint32_t avg16;
    // Effective counts, halved every 64 observations once the window fills.
    uint16_t weight, evidence, changed[CHOICES], helps[CHOICES];
    struct evaluation eval;
};
struct pair { uint32_t layers; uint16_t term; uint8_t a, b; };
struct trial {
    uint32_t at, seq;
    uint8_t id, mask;
    bool positive, valid;
};
struct transient {
    uint32_t down[POSITIONS], last_at, seq;
    uint64_t pressed;
    uint8_t last_pos;
    bool have_last;
    struct trial last, undo;
    uint32_t right_up;
    bool have_right_up;
};
struct learner {
    struct transient keys;
    uint32_t presses, intervals, overlaps, fast16, slow16, skipped;
    uint8_t count, pairs;
    struct pair combo[MAX_PAIRS];
    struct rule rules[MAX_RULES];
    bool paused, republish;
};

static inline uint32_t smooth(uint32_t mean16, uint32_t v, unsigned period) {
    if (!mean16) return v * 16;
    return (uint32_t)((int32_t)mean16 + ((int32_t)(v * 16) - (int32_t)mean16) / (int)period);
}

static inline unsigned choices(const struct rule *r) { return r->kind == THUMBS ? 7 : 5; }

// First five alternatives move the main timer. Last two vary only the release grace.
static inline unsigned threshold(const struct rule *r, unsigned i) {
    int ms = r->term + r->eval.delta + (i < 5 ? ((int)i - 2) * 5 : 0);
    return ms > 0 ? (unsigned)ms : 1U;
}

static inline bool predict(const struct rule *r, unsigned i, unsigned duration, unsigned right_up) {
    unsigned ms = threshold(r, i);
    if (r->kind == COMBO) return duration < ms;
    if (r->kind == THUMBS) {
        unsigned grace = 10 + r->eval.grace + (i == 5 ? -5 : i == 6 ? 5 : 0);
        if (right_up + grace < ms) ms = right_up + grace;
    }
    return duration >= ms;
}

static inline struct rule *get_rule(struct learner *m, uint8_t kind, uint8_t pos,
                                    uint8_t partner, uint16_t term) {
    for (unsigned i = 0; i < m->count; i++) {
        struct rule *r = &m->rules[i];
        if (r->kind == kind && r->pos == pos && r->partner == partner && r->term == term)
            return r;
    }
    if (m->count == MAX_RULES) { m->skipped++; return NULL; }
    struct rule *r = &m->rules[m->count++];
    r->kind = kind; r->pos = pos; r->partner = partner; r->term = term;
    return r;
}

#include "sosho_adapt.h"

static inline void observe_trial(struct learner *m, struct rule *r, uint32_t at,
                                 unsigned ms, unsigned right_up, bool positive, bool forced) {
    if (!r) return;
    struct transient *k = &m->keys;
    r->seen++;
    r->positive += positive;
    k->last.valid = false;
    // A quick tap, an interrupt or a delayed timer cannot be explained by duration alone.
    if (forced || ms > 3000 || positive != predict(r, 2, ms, right_up)) {
        r->excluded++;
        return;
    }
    r->eligible++;
    r->avg16 = smooth(r->avg16, ms, 16);
    if (r->weight >= 128) {
        r->weight /= 2; r->evidence /= 2;
        for (unsigned i = 0; i < choices(r); ++i) {
            r->changed[i] /= 2; r->helps[i] /= 2;
        }
    }
    r->weight++;
    struct trial now = {.at=at, .seq=k->seq, .id=(uint8_t)(r-m->rules),
                        .positive=positive, .valid=true};
    for (unsigned i = 0; i < choices(r); ++i) {
        if (predict(r, i, ms, right_up) != positive) {
            now.mask |= 1U << i;
            r->changed[i]++;
        }
    }
    struct trial undo = k->undo;
    k->undo.valid = false;
    // A single Backspace is never a training label. Require an immediate opposite
    // retry of the same rule. Credit only candidates that also preserve the retry.
    bool repair = undo.valid && undo.id == now.id && at - undo.at <= 1500 &&
                  k->seq - undo.seq <= 2 && undo.positive != now.positive;
    if (repair) {
        r->retried++; r->evidence++;
        for (unsigned i = 0; i < choices(r); ++i)
            if ((undo.mask & (1U << i)) && !(now.mask & (1U << i))) r->helps[i]++;
    }
    k->last = now;
    if (!m->paused && evaluate(r, now.mask, repair, repair ? undo.mask & ~now.mask : 0)) {
        m->republish=true;
        k->last.valid = false;
    }
}

// Conservative ranking. Each likely repair offsets up to eight unlabelled changes.
// A tie stays at the current value, then prefers the smallest adjustment.
static inline unsigned suggestion(const struct rule *r) {
    unsigned best = 2;
    int score = 0;
    if (r->weight < 30 || r->evidence < 3) return best;
    static const uint8_t order[] = {1,3,5,6,0,4};
    for (unsigned j = 0; j < sizeof(order); ++j) {
        unsigned i = order[j];
        if (i >= choices(r) || r->helps[i] < 3) continue;
        int value = 9 * r->helps[i] - r->changed[i];
        if (value > score) { best = i; score = value; }
    }
    return best;
}

static inline void observe(struct learner *m, struct sample e) {
    struct transient *k = &m->keys;
    if (e.kind == ERASE) {
        if (k->last.valid && e.at - k->last.at <= 600 && k->seq - k->last.seq == 1) {
            m->rules[k->last.id].erased++;
            k->undo = k->last; k->undo.at = e.at; k->undo.seq = k->seq;
        } else k->undo.valid = false;
        k->last.valid = false;
        return;
    }
    if (e.pos >= POSITIONS) return;
    uint64_t bit = UINT64_C(1) << e.pos;
    if (e.kind == RAW_UP) {
        if (e.pos == 41 && (k->pressed & bit)) {
            k->right_up = e.at; k->have_right_up = true;
        }
        k->pressed &= ~bit;
        return;
    }
    if (e.kind == RAW_DOWN) {
        if ((k->pressed & bit) && k->down[e.pos] == e.at) return; // combo replay
        k->pressed &= ~bit;
        uint32_t gap = e.at - k->last_at;
        k->seq++; m->presses++;
        if (k->have_last && gap <= 500 && (k->pressed & (UINT64_C(1) << k->last_pos))) {
            m->overlaps++;
            for (unsigned i = 0; i < m->pairs; ++i) {
                const struct pair *p = &m->combo[i];
                if (p->layers && (e.layer >= 32 || !(p->layers & (1U << e.layer)))) continue;
                if ((p->a == e.pos && p->b == k->last_pos) ||
                    (p->b == e.pos && p->a == k->last_pos)) {
                    struct rule *r = get_rule(m, COMBO, p->a, p->b, p->term);
                    observe_trial(m, r, e.at, gap, 0, r && predict(r,2,gap,0), false);
                    break;
                }
            }
        }
        if (k->have_last && gap >= 15 && gap <= 500) {
            m->intervals++;
            m->fast16 = smooth(m->fast16, gap, 8);
            m->slow16 = smooth(m->slow16, gap, 128);
        }
        if (e.pos == 38 || e.pos == 39) k->have_right_up = false;
        k->down[e.pos] = e.at; k->pressed |= bit;
        k->last_at = e.at; k->last_pos = e.pos; k->have_last = true;
        return;
    }
    if (!e.term || e.kind < LAYER_TAP || e.kind > OTHER_TAP || e.kind == COMBO) return;
    unsigned right = UINT16_MAX;
    if (e.kind == THUMBS && k->have_right_up) {
        uint32_t offset = k->right_up - (e.at - e.elapsed);
        if (offset <= e.elapsed) right = offset;
    }
    struct rule *r = get_rule(m, e.kind, e.pos, e.kind == THUMBS ? 41 : NO_KEY, e.term);
    struct trial previous = k->last;
    // For decisions the layer byte carries the offset captured at key-down.
    bool stale = r && e.layer != policy_code(&r->eval);
    observe_trial(m, r, e.at, e.elapsed, right, (e.flags & HELD) != 0,
                  stale || (e.flags & FORCED) != 0);
    // The Enter replay of a Space tap belongs to that same trial.
    if (e.pos == 41 && previous.valid && m->rules[previous.id].kind == THUMBS &&
        previous.seq == k->seq) k->last = previous;
}
