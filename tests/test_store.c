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

int main(void) {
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
