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
Path("filter_test.c").write_text(prelude +
    function("static void filter_clear(struct lll_filter *filter)") +
    function("void ull_filter_adv_update(uint8_t adv_fp)") +
    function("void ull_filter_scan_update(uint8_t scan_fp)") + main)
