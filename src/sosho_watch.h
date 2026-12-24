#pragma once
#include <stdint.h>
#include <stdbool.h>

// These callbacks only offer samples to a bounded queue. Never wait for the learner.
void sosho_position(uint32_t pos, bool down, uint32_t at);
void sosho_erase(uint32_t at);
void sosho_decision(uint32_t pos, uint32_t at, uint32_t duration, uint16_t term,
                    bool layer, bool modifier, bool thumbs, bool held, bool forced);

// Called only for an orderly software reboot.
void sosho_before_restart(void);
