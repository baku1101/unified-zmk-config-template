#include "../src/sosho_boot.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    assert(sizeof(struct wake_sample) == 16 && WAKE_DEPTH * BOOT_SLOTS == 60);
    assert(wake_ms(0) == 0 && wake_ms(60000) == 60000);
    assert(wake_ms(65536) == UINT16_MAX && wake_ms(BOOT_MISSING) == UINT16_MAX);
    struct boot_state state = {0};
    memset(state.r.ms, 0xff, sizeof(state.r.ms));
    int host = 0, split = 0;
    boot_once(&state, POST_START, 0);
    boot_once(&state, POST_START, 300);
    assert(state.r.ms[POST_START] == 0);
    boot_once(&state, LED_ON_FIRST, 500);
    boot_link(&state, &host, 700);
    boot_host_event(&state, &split, HID_READY, 710);
    boot_lost(&state, &split, 62);
    assert(state.r.ms[HID_READY] == BOOT_MISSING && state.r.drops == 0);
    boot_host_event(&state, &host, HOST_SECURE, 760);
    boot_lost(&state, &host, 62);
    boot_host_event(&state, &host, FIRST_TX, 780);
    assert(state.r.ms[FIRST_TX] == BOOT_MISSING && state.r.drops == 1);
    boot_link(&state, &host, 900);
    assert(state.r.ms[HOST_SECURE] == BOOT_MISSING);
    assert(state.r.ms[FIRST_LINK] == 700 && state.r.links == 2);
    boot_host_event(&state, &host, HOST_SECURE, 1100);
    boot_host_event(&state, &host, HID_READY, 1150);
    boot_host_event(&state, &host, FIRST_TX, 1200);
    boot_host_event(&state, &host, FIRST_TX, 1300);
    assert(state.r.ms[HOST_SECURE] == 1100 && state.r.ms[FIRST_TX] == 1200);
    assert(!boot_finished(&state, 5899) && boot_finished(&state, 5900));
    boot_lost(&state, &host, 8);
    assert(!boot_finished(&state, 5901) && boot_finished(&state, 60000));
    puts("PASS startup timestamps, peer isolation, link retries, save window");
    return 0;
}
