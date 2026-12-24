// cc -std=c11 -Wall -Wextra tests/test_shadow.c -o test-shadow && ./test-shadow
#include <assert.h>
#include <stdio.h>
#include "../src/sosho_shadow.h"

static struct learner m;
static void edge(uint32_t t, unsigned p, bool down) {
    observe(&m, (struct sample){.at=t,.kind=down ? RAW_DOWN : RAW_UP,.pos=p});
}
static void ht(unsigned p, unsigned kind, unsigned term, unsigned ms, unsigned flags, uint32_t t) {
    observe(&m,(struct sample){t,ms,term,kind,p,0,flags});
}
static void erase(uint32_t t) {
    edge(t,23,true);
    observe(&m,(struct sample){.at=t,.kind=ERASE});
    edge(t+20,23,false);
}
static void tap(uint32_t t, unsigned ms) {
    edge(t,29,true); edge(t+ms,29,false);
    ht(29,MOD_TAP,200,ms,ms>=200?HELD:0,t+ms);
}
static void test_feedback(void) {
    m = (struct learner){0};
    for(unsigned i=0;i<40;i++) tap(500*i,70);
    struct rule *r = m.rules;
    assert(r->seen == 40 && suggestion(r)==2);
    for (unsigned i=0;i<6;i++) {
        unsigned t=30000+2000*i;
        tap(t,195); erase(t+280); tap(t+450,265);
    }
    assert(r->retried==6 && r->erased==6 && suggestion(r)==1);
    assert(r->helps[1]==6 && r->helps[3]==0 && threshold(r,1)==195);
    tap(50000,195); erase(50300); tap(50400,190);
    tap(53000,195); erase(54000); tap(54100,285);
    tap(57000,195); edge(57200,11,true); edge(57250,11,false); erase(57300);
    assert(r->retried==6 && r->erased==7);
    ht(29,MOD_TAP,200,88,HELD|FORCED,60000);
    assert(r->excluded==1);
    for(unsigned i=0;i<1000;i++) tap(61000+500*i,195);
    assert(r->weight<=128 && r->evidence==0 && suggestion(r)==2);
    puts("PASS hold-tap retry, false corrections, interrupts and decay");
}
static void test_combo(void) {
    m=(struct learner){0};
    m.combo[m.pairs++] = (struct pair){1,50,19,20};
    edge(100,19,true); edge(100,19,true); edge(147,20,true);
    edge(150,19,false); edge(165,20,false);
    erase(300); edge(400,20,true); edge(458,19,true);
    struct rule *r=m.rules;
    assert(r->kind==COMBO && r->seen==2 && r->positive==1 && r->retried==1);
    assert(r->changed[1]==1 && r->helps[1]==1 && r->changed[2]==0);
    assert(m.presses==5 && m.overlaps==2 && m.intervals==4);
    assert(!predict(r,2,50,0));
    edge(510,20,false); edge(512,19,false); edge(570,19,true);
    observe(&m,(struct sample){.at=600,.kind=RAW_DOWN,.pos=20,.layer=1});
    assert(r->seen==2);
    puts("PASS saved combo thresholds, overlap, layer guard and duplicate replay");
}
static void test_thumb(void) {
    m=(struct learner){0};
    edge(0,38,true); edge(55,41,true); edge(105,41,false); edge(115,38,false);
    ht(38,THUMBS,135,115,HELD,115);
    struct rule *r=m.rules;
    assert(r->eligible==1 && r->changed[0]==0 && r->changed[6]==1);
    edge(400,38,true); edge(460,41,true); edge(532,38,false);
    ht(38,THUMBS,135,132,0,532); edge(552,41,false);
    ht(41,LAYER_TAP,200,92,0,552);
    assert(r->eligible==2 && r->changed[1]==1);
    erase(625); edge(705,38,true); edge(741,41,true); edge(866,38,false);
    ht(38,THUMBS,135,161,HELD,866);
    assert(r->retried==1 && r->helps[1]==1);
    assert(m.rules[1].kind==LAYER_TAP);
    puts("PASS thumb deadlines, grace, nested Enter replay and retry");
}
int main(void) {
    test_feedback(); test_combo(); test_thumb();
    m=(struct learner){0};
    edge(UINT32_MAX-99,0,true); edge(0,1,true);
    assert(m.fast16==1600 && m.slow16==1600);
    for(int i=0;i<44;i++) ht(i,LAYER_TAP,180,110,0,200);
    assert(m.count==MAX_RULES && m.skipped==44-MAX_RULES);
    puts("PASS bounded memory and timestamp rollover");
    return 0;
}
