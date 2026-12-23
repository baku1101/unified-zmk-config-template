"""Compile the pinned controller's filter update functions with a one-peer radio model."""
from pathlib import Path
import sys

src = Path(sys.argv[1]).read_text()
def function(signature):
    start = src.index(signature + "\n{")
    return src[start:src.index("\n}", start) + 2] + "\n"

prelude = r"""
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define CONFIG_BT_OBSERVER 1
#define CONFIG_BT_BROADCASTER 1
#define CONFIG_ZMK_SPLIT_ROLE_CENTRAL 1
#define CONFIG_ZMK_STUDIO 1
#define CONFIG_ZMK_RUNTIME_COMBO 1
#define IS_ENABLED(x) (x)
volatile uint32_t sosho_radio[16];
struct lll_filter { unsigned enable_bitmask, addr_type_bitmask; };
static struct lll_filter fal_filter, rl_filter;
static unsigned adv_policy, scan_policy, selected, rl_enable = 1;
static unsigned ull_adv_filter_pol_get(unsigned handle) { return adv_policy; }
static unsigned ull_scan_filter_pol_get(unsigned handle) { return scan_policy; }
static unsigned ull_adv_is_enabled(unsigned handle) { return !!adv_policy; }
static unsigned ull_scan_is_enabled(unsigned handle) { return !!scan_policy; }
static void fal_update(void) { fal_filter.enable_bitmask |= selected; }
static void rl_update(void) { rl_filter.enable_bitmask = 3; }
"""
main = r"""
int main(void) {
    check_startup();
    selected = 1;
    ull_filter_adv_update(2);
    adv_policy = 2;
    assert(fal_filter.enable_bitmask == 1);
    ull_filter_scan_update(0);
    printf("Mask after unfiltered split scan: %u\n", fal_filter.enable_bitmask);
#ifdef REPRODUCE
    assert(fal_filter.enable_bitmask == 0);
    return 0;
#else
    assert(fal_filter.enable_bitmask == 1 && sosho_radio[15] == 1);
    ull_filter_scan_update(1);
    assert(fal_filter.enable_bitmask == 1 && sosho_radio[15] == 2);
    sosho_radio[8] = 1;
    ull_filter_scan_update(0);
    assert(sosho_radio[15] == 2);
    adv_policy = 0;
    ull_filter_scan_update(0);
    assert(fal_filter.enable_bitmask == 0);
    selected = 2;
    ull_filter_scan_update(1);
    assert(fal_filter.enable_bitmask == 2);
    ull_filter_adv_update(2);
    assert(fal_filter.enable_bitmask == 2);
    puts("PASS shared filter survives split scan and releases on profile change");
    return 0;
#endif
}
"""
checks = 'static void check_startup(void) {}\n'
if "sosho_reject_kind" in src:
    checks = r"""
#include <string.h>
#define CONFIG_BT_CTLR_FAL_SIZE 3
#define CONFIG_BT_CTLR_RL_SIZE 3
#define FILTER_IDX_NONE 255
#define CONFIG_NVS_LOOKUP_CACHE_SIZE 2048
static struct { unsigned taken, id_addr_type; struct { uint8_t val[6]; } id_addr; } fal[3],rl[3];
#define LIST_MATCH(list,i,t,a) (list[i].taken && list[i].id_addr_type==((t)&1) && !memcmp(list[i].id_addr.val,a,6))
static unsigned ull_filter_rl_find(uint8_t t,const uint8_t *a,uint8_t *free_idx) {
    for(unsigned i=0;i<3;i++) if(LIST_MATCH(rl,i,t,a))return i;
    return 255;
}
""" + function("uint8_t sosho_reject_kind(uint8_t idx, uint8_t type, const uint8_t *addr)")
    src_filter = src
    src = (Path(sys.argv[1]).parents[3] / "fs/nvs/nvs.c").read_text()
    checks += function("static inline size_t nvs_lookup_cache_pos(uint16_t id)")
    src = src_filter
    checks += r"""
static void check_startup(void) {
    uint8_t known[6]={1},another[6]={2},unknown[6]={3};
    assert(sosho_reject_kind(255,0,known)==2);
    fal[1].taken=rl[0].taken=rl[1].taken=1;
    fal[1].id_addr.val[0]=rl[0].id_addr.val[0]=1;
    rl[1].id_addr.val[0]=2;
    assert(sosho_reject_kind(255,0,known)==0);
    assert(sosho_reject_kind(255,1,known)==2);
    assert(sosho_reject_kind(255,0,another)==1);
    assert(sosho_reject_kind(255,0,unknown)==2);
    assert(sosho_reject_kind(0,1,unknown)==0);
    assert(sosho_reject_kind(1,1,unknown)==1);
    fal[0].taken=1;
    assert(sosho_reject_kind(0,1,unknown)==2);
    for(unsigned i=0;i<1024;i++){
        assert(nvs_lookup_cache_pos(0x8000+i)==2*i);
        assert(nvs_lookup_cache_pos(0xc000+i)==2*i+1);
    }
    for(unsigned i=0;i<65536;i++)assert(nvs_lookup_cache_pos(i)<2048);
    puts("PASS paired NVS index and read-only rejection categories");
}
"""
Path("filter_test.c").write_text(prelude + checks +
    function("static void filter_clear(struct lll_filter *filter)") +
    function("void ull_filter_adv_update(uint8_t adv_fp)") +
    function("void ull_filter_scan_update(uint8_t scan_fp)") + main)
