// Two alternating checkpoints. Only aggregates have a representation on disk.
#pragma once
#include "sosho_shadow.h"

enum {
    SAVE_QUIET_MS = 15000, SAVE_MIN_MS = 300000, SAVE_MAX_MS = 600000,
    SAVE_RETRY_MS = 60000, ROW_BYTES = 84, ROWS_PER_PAGE = 3,
    PAGE_BYTES = ROW_BYTES * ROWS_PER_PAGE,
    PAGES = (MAX_RULES + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE,
    HEADER_BYTES = 36
};

struct checkpoint {
    uint8_t header[HEADER_BYTES];
    uint8_t pages[PAGES][PAGE_BYTES];
    uint8_t received, legacy;
};

struct save_clock {
    int64_t first, last, saved, retry;
    bool dirty, written;
};

static inline void changed_at(struct save_clock *c, int64_t now) {
    if (!c->dirty) c->first = now;
    c->dirty = true;
    c->last = now;
}

static inline int64_t save_delay(const struct save_clock *c, int64_t now) {
    if (!c->dirty) return -1;
    int64_t due = c->last + SAVE_QUIET_MS;
    if (c->written && due < c->saved + SAVE_MIN_MS) due = c->saved + SAVE_MIN_MS;
    if (due > c->first + SAVE_MAX_MS) due = c->first + SAVE_MAX_MS;
    if (due < c->retry) due = c->retry;
    return due > now ? due - now : 0;
}

static inline void put32(uint8_t *p, uint32_t n) {
    for (unsigned i=0; i<4; i++) p[i] = (uint8_t)(n >> (8*i));
}
static inline uint32_t get32(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

// CRC-32 over the manifest and exactly the pages referenced by it.
static inline uint32_t check_bytes(uint32_t crc, const uint8_t *p, size_t len) {
    for (size_t i=0; i<len; i++) {
        crc ^= p[i];
        for (unsigned b=0; b<8; b++)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return crc;
}
static inline unsigned page_count(unsigned rows) {
    return (rows + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;
}
static inline bool legacy_format(const struct checkpoint *s) {return s->header[3]=='1';}
static inline unsigned stored_pages(const struct checkpoint *s) {
    return legacy_format(s) ? (s->header[4]+4U)/5 : page_count(s->header[4]);
}
static inline uint32_t checkpoint_crc(const struct checkpoint *s) {
    uint32_t crc = check_bytes(UINT32_MAX, s->header, HEADER_BYTES - 4);
    for (unsigned i=0; i<stored_pages(s); i++)
        crc = check_bytes(crc, s->pages[i], legacy_format(s) ? 220 : PAGE_BYTES);
    return ~crc;
}
static inline void pack_row(uint8_t *p, const struct rule *r) {
    p[0]=r->kind; p[1]=r->pos; p[2]=r->partner;
    p[4]=(uint8_t)r->term; p[5]=(uint8_t)(r->term>>8);
    p[6]=(uint8_t)r->avg16; p[7]=(uint8_t)(r->avg16>>8);
    put32(p+8,r->seen); put32(p+12,r->eligible); put32(p+16,r->positive);
    put32(p+20,r->erased); put32(p+24,r->retried);
    p[28]=(uint8_t)r->weight; p[29]=(uint8_t)r->evidence;
    for (unsigned j=0; j<CHOICES; j++) {
        p[30+j]=(uint8_t)r->changed[j]; p[37+j]=(uint8_t)r->helps[j];
    }
}
static inline bool unpack_row(struct rule *r, const uint8_t *p) {
    r->kind=p[0]; r->pos=p[1]; r->partner=p[2];
    r->term=p[4] | (p[5]<<8); r->avg16=p[6] | (p[7]<<8);
    r->seen=get32(p+8); r->eligible=get32(p+12); r->positive=get32(p+16);
    r->erased=get32(p+20); r->retried=get32(p+24);
    r->weight=p[28]; r->evidence=p[29];
    if (r->kind<LAYER_TAP || r->kind>OTHER_TAP || r->pos>=POSITIONS || !r->term ||
        (r->partner!=NO_KEY && r->partner>=POSITIONS) || r->weight>128 ||
        r->evidence>r->weight || r->eligible>r->seen || r->positive>r->seen ||
        r->erased>r->eligible || r->retried>r->erased || r->avg16>48000) return false;
    r->excluded=r->seen-r->eligible;
    for (unsigned j=0; j<CHOICES; j++) {
        r->changed[j]=p[30+j]; r->helps[j]=p[37+j];
        if (r->changed[j]>r->weight || r->helps[j]>r->evidence) return false;
    }
    return true;
}
static inline void pack_extended(uint8_t *p, const struct rule *r) {
    pack_row(p,r);
    const struct evaluation *e=&r->eval;
    uint16_t a[]={e->n,e->repairs,e->before,e->before_repairs,e->after,e->after_repairs,
                  e->trials,e->reversions,e->changed[0],e->changed[1],e->changed[2],e->changed[3],
                  e->helps[0],e->helps[1],e->helps[2],e->helps[3]};
    for(unsigned j=0;j<16;j++){p[44+j*2]=(uint8_t)a[j];p[45+j*2]=(uint8_t)(a[j]>>8);}
    p[76]=e->delta+15;p[77]=e->grace+5;p[78]=e->previous+15;p[79]=e->previous_grace+5;
    p[80]=e->testing;p[81]=e->cooldown;p[82]=e->result;
}
static inline bool unpack_extended(struct rule *r,const struct checkpoint *s,unsigned i) {
    memset(r,0,sizeof(*r));
    if (legacy_format(s)) {
        if (!unpack_row(r,s->pages[i/5]+(i%5)*44)) return false;
        // Old Hold-Tap candidate steps were 10 ms. Never relabel those counts.
        if (r->kind!=THUMBS && r->kind!=COMBO) reset_window(r);
        return true;
    }
    const uint8_t *p=s->pages[i/ROWS_PER_PAGE]+(i%ROWS_PER_PAGE)*ROW_BYTES;
    if(!unpack_row(r,p)) return false;
    struct evaluation *e=&r->eval;
    uint16_t a[16];
    for(unsigned j=0;j<16;j++)a[j]=p[44+j*2]|(p[45+j*2]<<8);
    e->n=a[0];e->repairs=a[1];e->before=a[2];e->before_repairs=a[3];
    e->after=a[4];e->after_repairs=a[5];e->trials=a[6];e->reversions=a[7];
    for(unsigned j=0;j<4;j++){
        e->changed[j]=a[8+j];e->helps[j]=a[12+j];
        if(e->changed[j]>e->n || e->helps[j]>e->repairs)return false;
    }
    e->delta=(int)p[76]-15;e->grace=(int)p[77]-5;
    e->previous=(int)p[78]-15;e->previous_grace=(int)p[79]-5;
    e->testing=p[80];e->cooldown=p[81];e->result=p[82];
    return valid_delta(e->delta,e->grace,r->kind) &&
        valid_delta(e->previous,e->previous_grace,r->kind) &&
        (adjustable(r) || (!e->delta && !e->grace && !e->testing)) &&
        e->n<=1024 && e->repairs<=e->n && e->before<=1024 && e->before_repairs<=e->before &&
        e->after<=300 && e->after_repairs<=e->after && e->reversions<=e->trials &&
        e->testing<=1 && e->result<=2 && e->cooldown<=100 &&
        (!e->testing || (e->before>=100 && e->before_repairs>=5 && e->trials && !e->cooldown));
}
static inline void pack_stats(struct checkpoint *s, const struct learner *m, uint32_t seq) {
    memset(s,0,sizeof(*s));
    memcpy(s->header,"SL02",4);
    s->header[5]=m->paused;
    s->header[4]=m->count;
    put32(s->header+8,seq); put32(s->header+12,m->presses);
    put32(s->header+16,m->intervals); put32(s->header+20,m->overlaps);
    put32(s->header+24,m->slow16); put32(s->header+28,m->skipped);
    for (unsigned i=0;i<m->count;i++)
        pack_extended(s->pages[i/ROWS_PER_PAGE]+(i%ROWS_PER_PAGE)*ROW_BYTES, &m->rules[i]);
}
static inline bool good_checkpoint(const struct checkpoint *s) {
    if ((memcmp(s->header,"SL01",4) && memcmp(s->header,"SL02",4)) ||
        s->header[4]>MAX_RULES || s->header[5]>1) return false;
    unsigned mask=(1U<<stored_pages(s))-1;
    if ((s->legacy & mask)!=(legacy_format(s)?mask:0)) return false;
    if ((s->received & mask)!=mask || get32(s->header+32)!=checkpoint_crc(s)) return false;
    struct rule temp;
    for (unsigned i=0;i<s->header[4];i++)
        if (!unpack_extended(&temp,s,i))
            return false;
    return true;
}
static inline int pick_checkpoint(const struct checkpoint *banks) {
    bool a=good_checkpoint(&banks[0]), b=good_checkpoint(&banks[1]);
    if (!a) return b ? 1 : -1;
    if (!b) return 0;
    return (int32_t)(get32(banks[1].header+8)-get32(banks[0].header+8)) > 0 ? 1 : 0;
}
// Caller has already validated the selected bank. Never restore previous key states,
// retry context, active combo definitions or the short-term typing speed.
static inline void restore_stats(struct learner *m, const struct checkpoint *s) {
    memset(m,0,sizeof(*m));
    m->count=s->header[4];
    m->paused=s->header[5];
    m->presses=get32(s->header+12); m->intervals=get32(s->header+16);
    m->overlaps=get32(s->header+20); m->slow16=get32(s->header+24);
    m->skipped=get32(s->header+28);
    for (unsigned i=0;i<m->count;i++)
        unpack_extended(&m->rules[i],s,i);
}

typedef int (*store_writer)(const char *,const void *,size_t);
static inline int write_checkpoint(struct checkpoint *s, int bank, store_writer write_value) {
    char key[]="sosholrn/a0";
    key[9]=(char)('a'+bank);
    put32(s->header+32,checkpoint_crc(s));
    for (unsigned i=0;i<page_count(s->header[4]);i++) {
        key[10]=(char)('0'+i);
        int rc=write_value(key,s->pages[i],PAGE_BYTES);
        if (rc) return rc;
    }
    // The manifest is the commit point. The previous bank is untouched on failure.
    key[10]='h';
    return write_value(key,s->header,HEADER_BYTES);
}
