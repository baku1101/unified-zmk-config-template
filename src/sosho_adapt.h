// Included by sosho_shadow.h after the learner types and threshold functions.
#pragma once
enum { ADAPT_FIRST = 100, ADAPT_REPAIRS = 5, ADAPT_NEXT = 300, ADAPT_MORE = 10 };
static inline bool adjustable(const struct rule *r) {
    return (r->kind == COMBO && r->term >= 20 && r->term <= 500) ||
           r->kind == THUMBS || ((r->kind == LAYER_TAP || r->kind == MOD_TAP ||
            r->kind == OTHER_TAP) && r->term >= 80 && r->term <= 1000);
}
static inline uint8_t policy_code(const struct evaluation *e) {
    return (uint8_t)(((e->delta / 5 + 3) | ((e->grace / 5 + 1) << 3)) ^ 11);
}
static inline void reset_window(struct rule *r) {
    r->weight = r->evidence = 0;
    memset(r->changed, 0, sizeof(r->changed));
    memset(r->helps, 0, sizeof(r->helps));
    struct evaluation *e = &r->eval;
    e->n = e->repairs = 0;
    memset(e->changed, 0, sizeof(e->changed));
    memset(e->helps, 0, sizeof(e->helps));
}
static inline bool valid_delta(int d, int g, uint8_t kind) {
    int range = kind == COMBO ? 5 : 15;
    return d >= -range && d <= range && !(d % 5) && (g == 0 ||
        (kind == THUMBS && (g == 5 || g == -5)));
}
static inline bool evaluate(struct rule *r, unsigned mask, bool repair, unsigned fixes) {
    static const uint8_t ids[4] = {1,3,5,6};
    struct evaluation *e = &r->eval;
    if (e->cooldown) { --e->cooldown; return false; }
    if (e->n >= 1024) {
        e->n /= 2; e->repairs /= 2;
        for (int j=0; j<4; ++j) { e->changed[j]/=2; e->helps[j]/=2; }
    }
    ++e->n; e->repairs += repair;
    for (int j=0; j<4; ++j) {
        e->changed[j] += (mask >> ids[j]) & 1U;
        e->helps[j] += (fixes >> ids[j]) & 1U;
    }
    if (!adjustable(r)) return false;
    if (e->testing) {
        // Compare rates with integer products. Stop early on a large regression.
        uint32_t after = (uint32_t)e->repairs * e->before;
        uint32_t prior = (uint32_t)e->before_repairs * e->n;
        bool worse = e->n >= 20 && e->repairs >= 3 && after >= 2 * prior;
        if (!worse && e->n < (e->before < ADAPT_NEXT ? ADAPT_FIRST : ADAPT_NEXT)) return false;
        e->after = e->n; e->after_repairs = e->repairs;
        e->testing = 0;
        if (after >= prior) {
            e->delta = e->previous; e->grace = e->previous_grace;
            ++e->reversions; e->result = 2; e->cooldown = 100;
        } else e->result = 1;
        reset_window(r);
        return true;
    }
    unsigned min_n = e->trials ? ADAPT_NEXT : ADAPT_FIRST;
    unsigned min_fixes = e->trials ? ADAPT_MORE : ADAPT_REPAIRS;
    if (e->n < min_n || e->repairs < min_fixes || e->trials == UINT16_MAX) return false;
    int best = -1, score = 0;
    for (int j=0; j<(r->kind == THUMBS ? 4 : 2); ++j) {
        int step = (j&1) ? 5 : -5;
        if (!valid_delta(e->delta + (j<2 ? step : 0), e->grace + (j>=2 ? step : 0),r->kind)) continue;
        // Require repeated evidence in the same direction, including recent data.
        unsigned i = ids[j];
        if (e->helps[j] < min_fixes || e->helps[j] < 2U*e->helps[j^1]+1 ||
            r->helps[i] < 2 || 4U*r->helps[i] <= r->changed[i]) continue;
        int value = 4 * (int)e->helps[j] - (int)e->changed[j];
        if (value > score) { best = j; score = value; }
    }
    if (best < 0) return false;
    e->previous = e->delta; e->previous_grace = e->grace;
    e->before = e->n; e->before_repairs = e->repairs;
    e->after = e->after_repairs = 0;
    if (best < 2) e->delta += best ? 5 : -5;
    else e->grace += best == 3 ? 5 : -5;
    ++e->trials; e->testing = 1; e->result = 0;
    reset_window(r);
    return true;
}
