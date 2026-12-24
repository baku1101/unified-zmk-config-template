#pragma once
#include <stdint.h>
#include <stdbool.h>

// These callbacks only offer samples to a bounded queue. Never wait for the learner.
void sosho_position(uint32_t pos, bool down, uint32_t at);
void sosho_erase(uint32_t at);
void sosho_decision(uint32_t pos, uint32_t at, uint32_t duration, uint16_t term,
                    bool layer, bool modifier, bool thumbs, bool held, bool forced, uint8_t code);

uint8_t sosho_timing(uint32_t pos, int base, bool layer, bool modifier, bool thumbs);
void sosho_combo_begin(void);
uint16_t sosho_combo_timeout(uint32_t a,uint32_t b,uint16_t base);
static inline int sosho_shift(uint8_t code) { return (((code ^ 11) & 7) - 3) * 5; }
static inline int sosho_grace(uint8_t code) { return 10 + (((code ^ 11) >> 3) - 1) * 5; }

// Called only for an orderly software reboot.
void sosho_before_restart(void);
