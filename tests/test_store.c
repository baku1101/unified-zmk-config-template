// Host test for the same checkpoint codec and commit protocol used by the keyboard.
#include <stdio.h>
#include <assert.h>
#include "../src/sosho_store.h"

static struct checkpoint flash[2];
static int fail_after, writes;
static int emulate_write(const char *key, const void *v, size_t n) {
    assert(!strncmp(key,"sosholrn/",9) && strlen(key)==11 && n<=256);
    assert(key[9]=='a' || key[9]=='b');
    if (writes++==fail_after) return -28;
    struct checkpoint *bank=&flash[key[9]-'a'];
    if (key[10]=='h') {
        assert(n==HEADER_BYTES);
        memcpy(bank->header,v,n);
    } else {
        unsigned page=(unsigned)(key[10]-'0');
        assert(page<PAGES && n==PAGE_BYTES);
        bank->received |= 1U<<page;
        memcpy(bank->pages[page],v,n);
    }
    return 0;
}

static void test_clock(void) {
    struct save_clock c={0};
    assert(save_delay(&c,0)==-1);
    changed_at(&c,100);
    assert(save_delay(&c,100)==15000);
    changed_at(&c,1100);
    assert(save_delay(&c,15100)==1000 && save_delay(&c,16100)==0);
    c=(struct save_clock){.written=true,.saved=16100};
    changed_at(&c,18000);
    assert(save_delay(&c,33000)==283100);
    for(int i=19000;i<618000;i+=1000) changed_at(&c,i);
    assert(save_delay(&c,617000)==1000 && save_delay(&c,618000)==0);
    c.retry=678000;
    assert(save_delay(&c,618000)==60000);
    puts("PASS save when quiet, rate limit, continuous typing deadline, retry");
}

static void test_migration(void) {
    struct checkpoint old={0};
    memcpy(old.header,"SL01",4);
    old.header[4]=6;old.legacy=old.received=3;
    put32(old.header+8,2);put32(old.header+12,177);
    for (unsigned i=0;i<6;i++){
        struct rule r={.kind=LAYER_TAP,.pos=i,.term=180,.partner=NO_KEY,.eligible=90,.seen=95,
                       .retried=6,.erased=8,.weight=90,.evidence=6};
        pack_row(old.pages[i/5]+44*(i%5),&r);
    }
    put32(old.header+32,checkpoint_crc(&old));
    assert(good_checkpoint(&old));
    struct learner m;restore_stats(&m,&old);
    assert(m.count==6 && m.presses==177 && m.rules[5].retried==6 && !m.rules[5].eval.n);
    old.legacy=1;assert(!good_checkpoint(&old));
    puts("PASS SL01 aggregate migration, reject mixed-generation pages");
}
static void test_adapt(void) {
    struct learner m={0},back;
    struct rule *r=get_rule(&m,MOD_TAP,2,NO_KEY,200);
    unsigned t=0;
    for(int i=0;i<89;i++) observe_trial(&m,r,++t,60,999,false,false);
    for(int i=0;i<5;i++){
        observe_trial(&m,r,++t,196,999,false,false);
        m.keys.undo=m.keys.last; r->erased++;
        observe_trial(&m,r,++t,250,999,true,false);
    }
    assert(r->eval.n==99 && r->eval.repairs==5 && !r->eval.testing);
    observe_trial(&m,r,++t,90,999,false,false);
    assert(r->eval.testing && threshold(r,2)==195 && r->eval.before==100);
    struct checkpoint s;
    pack_stats(&s,&m,1);s.received=1;put32(s.header+32,checkpoint_crc(&s));
    assert(good_checkpoint(&s));restore_stats(&back,&s);r=back.rules;
    assert(r->eval.testing && r->eval.before_repairs==5 && threshold(r,2)==195);
    for(int i=0;i<20;i++)evaluate(r,0,i<3,0);
    assert(r->eval.reversions==1 && !r->eval.testing && r->eval.cooldown==100 && threshold(r,2)==200);
    for(int i=0;i<100;i++)evaluate(r,0,false,0);
    assert(!r->eval.n && !r->eval.cooldown);
    r=m.rules;
    for(int i=0;i<100;i++)evaluate(r,0,i<2,0);
    assert(r->eval.result==1 && threshold(r,2)==195 && r->eval.after_repairs==2);
    r->helps[3]=10;r->changed[3]=10;
    for(int i=0;i<299;i++)evaluate(r,0,i<10,i<10?8:0);
    assert(!r->eval.testing); evaluate(r,0,false,0);
    assert(r->eval.testing && r->eval.before==300 && threshold(r,2)==200);
    for(int i=0;i<300;i++)evaluate(r,0,i%30==29,0);
    assert(r->eval.result==2 && threshold(r,2)==195);
    assert(!valid_delta(10,0,COMBO) && !valid_delta(-20,0,MOD_TAP));
    assert(!valid_delta(5,10,THUMBS) && !valid_delta(5,5,COMBO));
    struct rule *c=get_rule(&m,COMBO,19,20,50);
    c->helps[1]=5;c->changed[1]=5;
    for(int i=0;i<100;i++)evaluate(c,0,i<5,i<5?2:0);
    assert(c->eval.testing && threshold(c,2)==45 && !predict(c,2,47,0));
    struct rule *h=get_rule(&m,THUMBS,38,41,135);
    h->helps[6]=5;h->changed[6]=5;
    for(int i=0;i<100;i++)evaluate(h,0,i<5,i<5?64:0);
    assert(h->eval.testing && h->eval.grace==5 && !predict(h,2,112,100));
    puts("PASS 100/5, 300/10, restore trial, early rollback, cooldown, keep, tie rollback, combo and grace");
}

int main(void) {
    test_migration();test_adapt();
    test_clock();
    assert(pick_checkpoint(flash)==-1);
    struct learner m={0}, out={0};
    struct checkpoint tmp;
    m.keys.pressed=123; m.keys.last.valid=true; m.combo[0].term=41; m.pairs=1;
    m.presses=5000; m.intervals=3456; m.overlaps=78; m.skipped=3;
    m.slow16=1900; m.fast16=1200;
    for(unsigned i=0;i<MAX_RULES;i++) {
        struct rule *r=get_rule(&m,LAYER_TAP,i,NO_KEY,200);
        r->seen=101+i; r->eligible=95; r->excluded=r->seen-r->eligible;
        r->positive=31; r->erased=7; r->retried=4; r->weight=95; r->evidence=4;
        r->avg16=48000; r->changed[1]=9; r->helps[1]=4;
    }
    pack_stats(&tmp,&m,10); fail_after=-1;
    assert(write_checkpoint(&tmp,0,emulate_write)==0 && pick_checkpoint(flash)==0);
    restore_stats(&out,&flash[0]);
    assert(out.count==MAX_RULES && out.presses==5000 && out.intervals==3456);
    assert(!out.keys.pressed && !out.keys.last.valid && !out.pairs && !out.fast16);
    assert(out.slow16==1900 && out.skipped==3 && out.overlaps==78);
    for(unsigned i=0;i<MAX_RULES;i++) {
        assert(out.rules[i].seen==101+i && out.rules[i].excluded==6+i);
        assert(out.rules[i].avg16==48000 && suggestion(&out.rules[i])==1);
    }
    m.presses++; m.rules[0].seen++;
    pack_stats(&tmp,&m,11);
    for(int fail=0;fail<=PAGES;fail++) {
        writes=0; fail_after=fail;
        assert(write_checkpoint(&tmp,1,emulate_write)==-28);
        assert(pick_checkpoint(flash)==0);
    }
    fail_after=-1;
    assert(!write_checkpoint(&tmp,1,emulate_write) && pick_checkpoint(flash)==1);
    flash[1].pages[4][0]^=1;
    assert(pick_checkpoint(flash)==0);
    flash[1].pages[4][0]^=1;
    flash[1].header[4]=255;
    assert(pick_checkpoint(flash)==0);
    flash[0].received=0;
    assert(pick_checkpoint(flash)==-1);
    m.count=0;
    pack_stats(&tmp,&m,UINT32_MAX);
    assert(!write_checkpoint(&tmp,0,emulate_write));
    pack_stats(&tmp,&m,0);
    assert(!write_checkpoint(&tmp,1,emulate_write) && pick_checkpoint(flash)==1);
    restore_stats(&out,&flash[1]);
    assert(out.count==0 && out.presses==5001);
    puts("PASS all 24 rows, history-free restart, every interrupted page, CRC, fallback, wrap");
    return 0;
}
