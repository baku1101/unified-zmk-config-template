#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#define CONFIG_ZMK_BLE_ACTIVE_PROFILE_ONLY 1
#define CONFIG_ZMK_BLE_ACTIVE_PROFILE_RECONNECT_INTERVAL_MS 5000
#define CONFIG_BT_SMP_ALLOW_UNAUTH_OVERWRITE 0
#define CONFIG_ZMK_BLE_PASSKEY_ENTRY 0
#define CONFIG_SETTINGS 0
#define IS_ENABLED(x) (x)
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define ARG_UNUSED(x) (void)(x)
#define LOG_DBG(...) ((void)0)
#define LOG_WRN(...) ((void)0)
#define LOG_ERR(...) ((void)0)
#define ZMK_BLE_PROFILE_COUNT 5
#define BT_ADDR_LE_STR_LEN 32
#define BT_CONN_TYPE_LE 1
#define BT_CONN_ROLE_CENTRAL 0
#define BT_CONN_ROLE_PERIPHERAL 1
#define BT_CONN_STATE_DISCONNECTED 0
#define BT_CONN_STATE_CONNECTED 2
#define BT_CONN_STATE_DISCONNECTING 3
#define BT_ID_DEFAULT 0
#define BT_HCI_ERR_REMOTE_USER_TERM_CONN 0x13
#define BT_HCI_ERR_AUTH_FAIL 5
#define BT_SECURITY_ERR_PAIR_NOT_ALLOWED 6
#define BT_SECURITY_ERR_SUCCESS 0
#define BT_LE_ADV_OPT_CONN 3
#define BT_LE_ADV_OPT_ONE_TIME 2
#define BT_LE_ADV_OPT_USE_NAME 4
#define BT_LE_ADV_OPT_FORCE_NAME_IN_AD 8
#define BT_LE_ADV_OPT_FILTER_CONN 128
#define SOSHO_PEER_TEST 1
#define BT_LE_ADV_OPT_DIR_ADDR_RPA 32
volatile uint32_t sosho_radio[16], sosho_reject[6], sosho_guard[6];
#define ATOMIC_INIT(x) x
#define BT_GAP_ADV_FAST_INT_MIN_1 48
#define BT_GAP_ADV_FAST_INT_MAX_1 96
#define BT_GAP_ADV_FAST_INT_MIN_2 160
#define BT_GAP_ADV_FAST_INT_MAX_2 240
#define BT_DATA_BYTES(...) {0}
#define BT_LE_ADV_PARAM(opts,min,max,p) (&(struct bt_le_adv_param){opts,min,max})
#define BT_LE_ADV_CONN_DIR_LOW_DUTY(p) BT_LE_ADV_PARAM(1,160,240,p)
#define K_MSEC(x) (x)
typedef struct {uint8_t type;uint8_t value;} bt_addr_le_t;
static const bt_addr_le_t empty_addr={0,0};
#define BT_ADDR_LE_ANY (&empty_addr)
struct zmk_ble_profile {bt_addr_le_t peer;char name[16];};
struct bt_conn_info {int type,role,state;};
struct bt_conn {bt_addr_le_t peer;struct bt_conn_info info;int refs,disconnects;};
struct bt_le_adv_param {unsigned options;int interval_min,interval_max;int id;const bt_addr_le_t *peer;};
struct bt_data {int dummy;};
struct bt_conn_pairing_feat {int dummy;};
enum bt_security_err { TEST_SECURITY_FAILURE=7 };
struct k_spinlock {int dummy;};
typedef int k_spinlock_key_t;
typedef int atomic_t;
struct k_work {void (*fn)(struct k_work *);};
struct k_work_delayable {struct k_work work;};
#define K_WORK_DEFINE(name,cb) static struct k_work name={cb}
#define K_WORK_DELAYABLE_DEFINE(name,cb) static struct k_work_delayable name={{cb}}
static struct bt_conn connections[8];
static bool ready,adv_active;
static unsigned adv_options;
static int last_min;
static bt_addr_le_t accepted_peer;
static int queued,retry_scheduled,retry_delay,stops,starts,unpairs,profile_saves,last_saved_profile;
static int add_error;
static int guard_delay, direct_error, direct_count;
static int atomic_get(atomic_t *p){return *p;}
static k_spinlock_key_t k_spin_lock(struct k_spinlock *l){return 0;}
static void k_spin_unlock(struct k_spinlock *l,k_spinlock_key_t k){}
static int atomic_set(atomic_t *p,int v){int old=*p;*p=v;return old;}
static int bt_addr_le_cmp(const bt_addr_le_t*a,const bt_addr_le_t*b){return memcmp(a,b,sizeof(*a));}
static bool bt_addr_le_eq(const bt_addr_le_t*a,const bt_addr_le_t*b){return !bt_addr_le_cmp(a,b);}
static const bt_addr_le_t *bt_conn_get_dst(const struct bt_conn *c){return &c->peer;}
static struct bt_conn *bt_conn_ref(struct bt_conn *c){c->refs++;return c;}
static void bt_conn_unref(struct bt_conn *c){assert(c->refs>0);c->refs--;}
static int bt_conn_get_info(const struct bt_conn *c,struct bt_conn_info *i){*i=c->info;return 0;}
static struct bt_conn *bt_conn_lookup_addr_le(int id,const bt_addr_le_t*a){for(int i=0;i<8;i++){if(connections[i].info.state!=0&&bt_addr_le_eq(a,&connections[i].peer))return bt_conn_ref(&connections[i]);}return NULL;}
static int bt_conn_disconnect(struct bt_conn*c,int reason){c->disconnects++;c->info.state=BT_CONN_STATE_DISCONNECTING;return 0;}
static void bt_conn_foreach(int type,void(*cb)(struct bt_conn*,void*),void *p){for(int i=0;i<8;i++)if(connections[i].info.state)cb(&connections[i],p);}
static bool bt_is_ready(void){return ready;}
static int bt_le_adv_stop(void){stops++;adv_active=false;return 0;}
static int bt_le_filter_accept_list_clear(void){assert(!adv_active);accepted_peer=empty_addr;return 0;}
static int bt_le_filter_accept_list_add(const bt_addr_le_t*a){assert(!adv_active);if(add_error)return add_error;accepted_peer=*a;return 0;}
static int bt_le_adv_start(const struct bt_le_adv_param*p,struct bt_data*d,size_t n,void*s,size_t l){
    assert(!adv_active);
    if(p->peer){
        assert(!d&&!n&&!s&&!l&&accepted_peer.value&&bt_addr_le_eq(&accepted_peer,p->peer));
        assert(!p->interval_min&&!p->interval_max&&p->options==BT_LE_ADV_OPT_CONN);
        direct_count++;
        if(direct_error)return direct_error;
    }
    adv_active=true;adv_options=p->options;last_min=p->interval_min;starts++;return 0;
}
static int k_work_submit(struct k_work *w){queued=1;return 1;}
static void guard_check(struct k_work *work);
static int k_work_reschedule(struct k_work_delayable*w,int delay){if(w->work.fn==guard_check){guard_delay=delay;return 1;}retry_scheduled=1;retry_delay=delay;return 1;}
static int k_work_cancel_delayable(struct k_work_delayable*w){if(w->work.fn==guard_check){guard_delay=0;return 0;}retry_scheduled=0;return 0;}
static void *k_current_get(void){return NULL;}
static void bt_addr_le_to_str(const bt_addr_le_t*a,char*s,size_t n){snprintf(s,n,"peer-%u",a->value);}
static int bt_unpair(int id,const bt_addr_le_t*a){unpairs++;return 0;}
static void raise_profile_changed_event(void){}
static struct k_work raise_profile_changed_event_work;
static int ble_save_profile(void){profile_saves++;return 0;}
bool zmk_ble_active_profile_is_open(void);
bool zmk_ble_profile_is_open(uint8_t index);
bool zmk_ble_profile_is_connected(uint8_t index);
int zmk_ble_profile_index(const bt_addr_le_t *addr);
bt_addr_le_t *zmk_ble_active_profile_addr(void);
int update_advertising(void);
static bool zmk_ble_active_profile_is_connected(void);
static void set_profile_address(uint8_t index,const bt_addr_le_t *addr);
static int64_t clock_ms;
static int64_t k_uptime_get(void){return clock_ms;}
#define MIN(a,b) ((a)<(b)?(a):(b))
#include "boot_gate.inc"
#include "production.inc"
static void set_profile_address(uint8_t index,const bt_addr_le_t *addr){profiles[index].peer=*addr;last_saved_profile=index;}
static bool zmk_ble_active_profile_is_connected(void){return zmk_ble_profile_is_connected(active_profile);}
static void reset_test(void){release_pairing_connection(NULL);memset(profiles,0,sizeof(profiles));memset(connections,0,sizeof(connections));active_profile=0;profiles_loaded=true;ready=true;adv_active=false;advertising_status=ZMK_ADV_NONE;advertised_peer=empty_addr;advertising_restart=0;fast_discovery=1;directed_advertising_enabled=false;queued=retry_scheduled=stops=starts=unpairs=profile_saves=0;last_saved_profile=-1;add_error=0;for(int i=0;i<4;i++)profiles[i].peer.value=(uint8_t)(10+i);}
static struct bt_conn *host(int slot,int address,int role){struct bt_conn*c=&connections[slot];c->peer.value=(uint8_t)address;c->info=(struct bt_conn_info){BT_CONN_TYPE_LE,role,BT_CONN_STATE_CONNECTED};c->refs=1;return c;}
static void run_work(void){if(queued){queued=0;update_advertising_callback(&update_advertising_work);}}
static void connect_event(struct bt_conn*c){adv_active=false;connected(c,0);run_work();}
static void disconnected_event(struct bt_conn*c){c->info.state=BT_CONN_STATE_DISCONNECTED;disconnected(c,0x13);run_work();}
static void test_wake(void) {
    assert(defer_split_scan(750,false,false,false)==40);
    assert(defer_split_scan(930,false,false,false)==20);
    assert(defer_split_scan(950,false,false,false)==0);
    assert(defer_split_scan(960,false,false,false)==0);
    startup_finished=false; scan_due=-1;
    assert(defer_split_scan(800,false,false,false)==40);
    assert(defer_split_scan(840,false,false,true)==0);
    assert(defer_split_scan(850,false,false,false)==0); // never gate again after a drop
    startup_finished=false; scan_due=-1;
    assert(defer_split_scan(4995,false,false,false)==5);
    assert(defer_split_scan(5000,false,false,false)==0);
    startup_finished=false; scan_due=-1;
    assert(defer_split_scan(100,true,false,false)==0);
    startup_finished=false; scan_due=-1;
    assert(defer_split_scan(100,false,true,false)==0);
    reset_test(); clock_ms=500; update_advertising(); run_work();
    assert(last_min==32 && accepted_peer.value==10 && (adv_options & BT_LE_ADV_OPT_FILTER_CONN));
    clock_ms=5500; retry_advertising_callback(NULL); run_work();
    assert(last_min==160 && retry_scheduled && retry_delay==5000);
    puts("PASS split scan 200ms deadline, host release, no re-gating, USB and open profile");
}
static void guard_reset(void){
 reset_test();clock_ms=300;guard_used=guard_direct=false;direct_count=direct_error=0;
 sosho_radio[8]=0;
 for(int i=0;i<6;i++)sosho_guard[i]=0;
}
static void test_guard(void){
 guard_reset();update_advertising();run_work();
 assert(guard_direct&&guard_delay==180&&direct_count==1&&sosho_guard[0]==300);
 assert(starts==1&&!stops&&accepted_peer.value==10);
 clock_ms+=180;guard_check(NULL);run_work();
 assert(!guard_direct&&adv_active&&last_min==32&&sosho_guard[3]==480&&accepted_peer.value==10);
 assert((adv_options&BT_LE_ADV_OPT_FILTER_CONN)&&starts==2&&stops==1);
 guard_check(NULL);assert(direct_count==1&&unpairs==0);
 guard_reset();direct_error=-22;update_advertising();run_work();
 assert(direct_count==1&&sosho_guard[1]==23&&adv_active&&last_min==32&&accepted_peer.value==10);
 assert(adv_options&BT_LE_ADV_OPT_FILTER_CONN);
 guard_reset();clock_ms=1500;update_advertising();run_work();assert(!direct_count&&last_min==32);
 guard_reset();sosho_radio[8]=1;update_advertising();run_work();assert(!direct_count&&!stops);
 guard_reset();profiles[0].peer=empty_addr;update_advertising();run_work();
 assert(!direct_count&&adv_active&&!(adv_options&BT_LE_ADV_OPT_FILTER_CONN));
 guard_reset();update_advertising();run_work();zmk_ble_prof_select(1);guard_check(NULL);run_work();
 assert(direct_count==1&&accepted_peer.value==11&&(adv_options&BT_LE_ADV_OPT_FILTER_CONN));
 guard_reset();update_advertising();run_work();zmk_ble_prof_select(4);run_work();guard_check(NULL);
 assert(direct_count==1&&adv_active&&!accepted_peer.value&&!unpairs);
 guard_reset();update_advertising();run_work();sosho_radio[8]=1;
 guard_check(NULL);assert(!stops);
 connect_event(host(0,10,1));guard_check(NULL);assert(!adv_active&&!unpairs&&!sosho_guard[3]);
 puts("PASS first directed advertising, timed fallback, connection race, switch and pairing");
}
int main(void){
 test_guard();
 test_wake();
 reset_test();update_advertising();run_work();assert(last_min==48);retry_advertising_callback(NULL);run_work();assert(last_min==160);
 zmk_ble_prof_select(1);run_work();assert(last_min==48);zmk_ble_prof_select(4);run_work();assert(last_min==160);
 reset_test();update_advertising();run_work();assert(adv_active&&(adv_options&BT_LE_ADV_OPT_FILTER_CONN)&&accepted_peer.value==10);assert(unpairs==0);
 struct bt_conn *old=host(0,10,1),*left=host(1,88,0);connect_event(old);assert(!adv_active);assert(zmk_ble_prof_select(1)==0);run_work();assert(old->disconnects==1&&left->disconnects==0);assert(accepted_peer.value==11&&adv_active);assert(unpairs==0&&profiles[0].peer.value==10);
 struct bt_conn *other=host(2,12,1);connect_event(other);assert(other->disconnects==1);assert(accepted_peer.value==11);assert(unpairs==0);
 reset_test();update_advertising();run_work();int prior_stops=stops;zmk_ble_prof_select(1);run_work();assert(stops>prior_stops&&accepted_peer.value==11);zmk_ble_prof_select(2);zmk_ble_prof_select(0);run_work();assert(accepted_peer.value==10&&active_profile==0);
 reset_test();zmk_ble_prof_select(4);run_work();assert(adv_active&&!(adv_options&BT_LE_ADV_OPT_FILTER_CONN));other=host(0,11,1);connect_event(other);assert(other->disconnects==1&&profiles[4].peer.value==0&&unpairs==0);
 struct bt_conn *fresh=host(1,99,1);connect_event(fresh);assert(!adv_active&&pairing_connection_matches(fresh));struct bt_conn *second=host(2,100,1);connect_event(second);assert(second->disconnects==1&&pairing_connection_matches(fresh));assert(auth_pairing_accept(fresh,NULL)==BT_SECURITY_ERR_SUCCESS);auth_pairing_complete(fresh,true);run_work();assert(profiles[4].peer.value==99&&last_saved_profile==4&&unpairs==0);assert(!has_pairing_connection()&&fresh->refs==1);
 reset_test();zmk_ble_prof_select(4);run_work();fresh=host(0,99,1);connect_event(fresh);zmk_ble_prof_select(1);run_work();assert(fresh->disconnects==1&&!has_pairing_connection());auth_pairing_complete(fresh,true);run_work();assert(last_saved_profile==-1&&profiles[1].peer.value==11&&profiles[4].peer.value==0);assert(unpairs==1);
 reset_test();zmk_ble_prof_select(4);run_work();fresh=host(0,99,1);connect_event(fresh);auth_pairing_failed(fresh,TEST_SECURITY_FAILURE);disconnected_event(fresh);assert(adv_active&&!has_pairing_connection()&&fresh->refs==1&&unpairs==0);
 reset_test();update_advertising();run_work();profiles[0].peer=empty_addr;update_advertising();run_work();assert(adv_active&&!(adv_options&BT_LE_ADV_OPT_FILTER_CONN));profiles[0].peer.value=77;update_advertising();run_work();assert((adv_options&BT_LE_ADV_OPT_FILTER_CONN)&&accepted_peer.value==77);
 reset_test();ready=false;update_advertising();run_work();assert(!adv_active&&retry_scheduled&&retry_delay==100);ready=true;retry_advertising_callback(NULL);run_work();assert(adv_active&&retry_scheduled&&retry_delay==5000);int previous_starts=starts;retry_advertising_callback(NULL);run_work();assert(starts>previous_starts&&unpairs==0);add_error=-5;zmk_ble_prof_select(1);run_work();assert(!adv_active&&retry_scheduled&&retry_delay==100);add_error=0;retry_advertising_callback(NULL);run_work();assert(adv_active&&accepted_peer.value==11&&retry_delay==5000);
 reset_test();update_advertising();run_work();previous_starts=starts;zmk_ble_prof_select(0);run_work();assert(starts>previous_starts&&unpairs==0);old=host(0,10,1);connect_event(old);assert(!retry_scheduled);zmk_ble_prof_select(0);run_work();assert(old->disconnects==0&&!retry_scheduled);
 reset_test();assert(zmk_ble_prof_select(5)==-ERANGE&&active_profile==0&&profile_saves==0);puts("PASS: production BLE policy: switching, racing reconnects, split preservation, pairing, cancellation, accept-list refresh, retries, bond retention.");return 0;
}
