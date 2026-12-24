#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
#include "../src/sosho_watch.h"
#define SOSHO_SHADOW 1
enum status { STATUS_UNDECIDED, STATUS_TAP, STATUS_HOLD_INTERRUPT, STATUS_HOLD_TIMER };
enum decision_moment { HT_KEY_DOWN, HT_KEY_UP, HT_OTHER_KEY_DOWN, HT_OTHER_KEY_UP, HT_TIMER_EVENT, HT_QUICK_TAP };
static const int number_config, other_config;
static const struct { const int *config; } thumb_device = {&number_config};
#define sosho_num (&thumb_device)
struct active_hold_tap {
    enum status status;
    const int *config;
    int position_of_first_other_key_pressed, position, param_tap;
    int64_t timestamp, thumb_deadline, work;
    uint8_t pair_code;
};
struct zmk_position_state_changed { int position; bool state; int64_t timestamp; };
static int64_t now_ms;
static int64_t k_uptime_get(void) { return now_ms; }
static int k_work_reschedule(int64_t *work, int64_t delay) {
    assert(delay > 0);
    *work = now_ms + delay;
    return 1;
}
static void decide_hold_tap(struct active_hold_tap *ht, enum decision_moment event);
#define K_MSEC(x) x
#include "hold.c"
struct zmk_hid_mouse_report_body {uint8_t buttons; int16_t d_x, d_y, d_scroll_y, d_scroll_x;};
#define CONFIG_ZMK_BLE_MOUSE_REPORT_QUEUE_SIZE 20
#define K_MSGQ_DEFINE(name,type,len,align) static int name
#define K_NO_WAIT 0
#define LOG_DBG(...)
#define BT_SECURITY_L2 2
#define k_work_submit_to_queue(a,b) ((void)0)
struct k_work {int dummy;};
struct bt_conn {int dummy;};
struct bt_gatt_notify_params {int *attr; void *data; int len;};
struct {int attrs[15];} hog_svc;
static int profile,offline,head,count,num;
static struct zmk_hid_mouse_report_body output[32];
static int k_msgq_get(int *q, void *v,int timeout);
static int k_msgq_put(int *q, void *v,int timeout);
static int zmk_ble_active_profile_index(void){return profile;}
static struct bt_conn *zmk_ble_active_profile_conn(void){static struct bt_conn conn;return offline?NULL:&conn;}
static int bt_gatt_notify_cb(struct bt_conn *c,struct bt_gatt_notify_params *p){
    assert(p->attr==&hog_svc.attrs[13] && p->len==sizeof(output[0]));
    memcpy(&output[num++],p->data,p->len);
    return 0;
}
static void bt_conn_set_security(struct bt_conn *c,int l){}
static void bt_conn_unref(struct bt_conn *c){}
#include "hog.c"
#include "mouse_send.c"
static struct queued_mouse queue[20];
static int k_msgq_get(int *q,void *v,int timeout){
    if(!count)return -1;
    *(struct queued_mouse *)v=queue[head++%20];count--;return 0;
}
static int k_msgq_put(int *q,void *v,int timeout){
    if(count==20)return -1;
    queue[(head+count++)%20]=*(struct queued_mouse *)v;return 0;
}
static void move(int x,int y,int btn,int wh){
    struct zmk_hid_mouse_report_body b={btn,x,y,wh,0};
    assert(zmk_hog_send_mouse_report(&b)==0);
}
static void flush(void){num=0;send_mouse_report_callback(NULL);assert(!count);}
static void decide_hold_tap(struct active_hold_tap *ht, enum decision_moment event) {
    if (ht->status == STATUS_UNDECIDED) decide_hold_preferred(ht, event);
}

static bool thumb_event(struct active_hold_tap *ht, int key, bool down, int at) {
    struct zmk_position_state_changed ev = {key, down, ht->timestamp+at};
    now_ms = ev.timestamp;
    return sosho_thumb_pair(ht,&ev);
}

// Return whether this trace selects the number layer. Times relative to Space down.
static int number_layer(int ed, int eu, int su) {
    if (ed<0 || ed>=su) return 0;
    struct active_hold_tap ht = {STATUS_UNDECIDED,&number_config,41,38,SPACE,1000,0,0};
    assert(thumb_event(&ht,41,true,ed));
    if (ed<135) {
        assert(ht.status==STATUS_UNDECIDED && ht.work==1135);
        if (eu<su && eu<135) {
            assert(thumb_event(&ht,41,false,eu));
            assert(ht.work==1000+(eu+10<135 ? eu+10 : 135));
        }
        if (sosho_thumb_expired(&ht,1000+su)) decide_hold_tap(&ht,HT_TIMER_EVENT);
        decide_hold_tap(&ht,HT_KEY_UP);
    }
    return ht.status==STATUS_HOLD_TIMER;
}
static void test_thumb(void) {
    struct active_hold_tap tuned={STATUS_UNDECIDED,&number_config,41,38,SPACE,1000,0,0,15};
    assert(sosho_shift(tuned.pair_code)==5 && sosho_grace(tuned.pair_code)==5);
    assert(thumb_event(&tuned,41,true,30) && tuned.work==1140);
    assert(thumb_event(&tuned,41,false,90) && tuned.work==1095);
    assert(!number_layer(30,90,99) && number_layer(30,90,100));
    assert(!number_layer(60,150,134) && number_layer(60,150,135));
    assert(!number_layer(60,130,134) && number_layer(60,130,135));
    assert(!number_layer(60,120,129) && number_layer(60,120,130));
    assert(!number_layer(60,150,125) && number_layer(135,165,150));
    assert(number_layer(130,165,150) && !number_layer(160,200,90));
    assert(!number_layer(-30,70,80));
    struct active_hold_tap ht={STATUS_UNDECIDED,&number_config,41,39,SPACE,1000,0,0};
    assert(thumb_event(&ht,41,true,12) && thumb_event(&ht,41,false,70));
    assert(thumb_event(&ht,41,true,74) && ht.work==1080);
    assert(thumb_event(&ht,7,true,75) && ht.work==1080);
    ht.config=&other_config;
    assert(!thumb_event(&ht,41,true,12));
    ht.config=&number_config;
    for(int pos=0;pos<44;pos++){
        if(pos==41)continue;
        ht.position_of_first_other_key_pressed=pos;
        assert(!thumb_event(&ht,pos,true,20));
    }
    puts("PASS 135 ms and 10 ms boundaries, repeated thumb, other bindings and positions");
}
int main(int argc, char **argv){
    if (argc==2 && !strcmp(argv[1],"--replay")) {
        int ed, eu, su;
        while(scanf("%d%d%d",&ed,&eu,&su)==3) printf("%d\n",number_layer(ed,eu,su));
        return 0;
    }
    for(int pos=0;pos<44;pos++){
        assert(fast_space(pos,SPACE,1)==(pos==38 || pos==39));
        assert(!fast_space(pos,SPACE,2));
        assert(!fast_space(pos,SPACE+1,1));
    }
    puts("PASS both left thumb slots, all other positions, non-Space and non-LT");
    struct active_hold_tap t={0};
    decide_hold_preferred(&t,HT_KEY_DOWN);assert(t.status==STATUS_UNDECIDED);
    decide_hold_preferred(&t,HT_KEY_UP);assert(t.status==STATUS_TAP);
    t.status=STATUS_UNDECIDED;decide_hold_preferred(&t,HT_OTHER_KEY_DOWN);assert(t.status==STATUS_HOLD_INTERRUPT);
    t.status=STATUS_UNDECIDED;decide_hold_preferred(&t,HT_TIMER_EVENT);assert(t.status==STATUS_HOLD_TIMER);
    puts("PASS tap, interrupt before timer, hold deadline");
    test_thumb();
    for(int i=0;i<20;i++)move(4,-3,0,0);
    flush();assert(num==1 && output[0].d_x==80 && output[0].d_y==-60);
    move(1,1,0,0);move(1,1,1,0);move(2,2,1,0);move(0,0,1,1);move(0,0,0,0);flush();
    assert(num==4 && output[1].buttons==1 && output[1].d_x==3 && output[2].d_scroll_y==1 && !output[3].buttons);
    move(32767,0,0,0);move(1,0,0,0);move(-32768,0,0,0);move(-1,0,0,0);flush();assert(num==4);
    move(6,0,0,0);profile=1;move(2,0,0,0);flush();assert(num==1 && output[0].d_x==2);
    offline=1;move(2,0,0,0);flush();assert(!num);offline=0;
    for(int i=0;i<20;i++)move(1,0,1,0);
    move(0,0,0,0);flush();assert(num==2 && !output[1].buttons);
    puts("PASS motion, drag, wheel, reversal, overflow, host change, disconnect, saturation");
    return 0;
}
