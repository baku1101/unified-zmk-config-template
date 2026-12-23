#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
enum status { STATUS_UNDECIDED, STATUS_TAP, STATUS_HOLD_INTERRUPT, STATUS_HOLD_TIMER };
enum decision_moment { HT_KEY_DOWN, HT_KEY_UP, HT_OTHER_KEY_DOWN, HT_OTHER_KEY_UP, HT_TIMER_EVENT, HT_QUICK_TAP };
struct positional_config { int hold_trigger_key_positions_len; int *hold_trigger_key_positions; };
struct active_hold_tap {
    enum status status;
    const struct positional_config *config;
    int position_of_first_other_key_pressed;
};
#include "hold.c"
struct zmk_hid_mouse_report_body {uint8_t buttons; int16_t d_x, d_y, d_scroll_y, d_scroll_x;};
#define CONFIG_ZMK_BLE_MOUSE_REPORT_QUEUE_SIZE 20
#define K_MSGQ_DEFINE(name,type,len,align) static int name
#define K_NO_WAIT 0
#define K_MSEC(x) x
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
int main(void){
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
    const struct positional_config cfg = {sizeof(triggers)/sizeof(triggers[0]), triggers};
    for (int pos=0; pos<44; pos++) {
        struct active_hold_tap key = {STATUS_UNDECIDED, &cfg, pos};
        decide_hold_preferred(&key, HT_OTHER_KEY_DOWN);
        decide_positional_hold(&key);
        assert(key.status == (pos == 41 ? STATUS_TAP : STATUS_HOLD_INTERRUPT));
    }
    struct active_hold_tap held = {STATUS_UNDECIDED, &cfg, -1};
    decide_hold_preferred(&held, HT_TIMER_EVENT);
    decide_positional_hold(&held);
    assert(held.status == STATUS_HOLD_TIMER);
    puts("PASS Space-Enter roll, instant layer on other positions, deliberate long hold for zero");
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
