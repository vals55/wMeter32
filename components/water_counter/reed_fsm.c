// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "reed_fsm.h"

void reed_fsm_set_timing(reed_fsm_t *f, uint32_t debounce_ms, uint32_t rearm_ms) {
    if (rearm_ms < debounce_ms) {
        rearm_ms = debounce_ms;
    }
    f->debounce_us = debounce_ms * 1000u;
    f->rearm_us = rearm_ms * 1000u;
}

void reed_fsm_init(reed_fsm_t *f, bool closed_now, int64_t now_us, uint32_t debounce_ms, uint32_t rearm_ms) {
    *f = (reed_fsm_t){ 0 };
    reed_fsm_set_timing(f, debounce_ms, rearm_ms);
    f->raw = closed_now;
    f->stable = closed_now;
    f->raw_since_us = now_us;
    f->armed = false;               /* взведёмся после устойчивого размыкания */
}

bool reed_fsm_step(reed_fsm_t *f, bool closed, int64_t now_us) {
    if (closed != f->raw) {
        f->raw = closed;
        f->raw_since_us = now_us;
        return false;
    }
    int64_t dur = now_us - f->raw_since_us;
    if (closed) {
        if (dur >= (int64_t)f->debounce_us && !f->stable) {
            f->stable = true;
            if (f->armed) {
                f->armed = false;
                f->pulses++;
                f->interval_us = f->last_pulse_us ? (now_us - f->last_pulse_us) : 0;
                f->last_pulse_us = now_us;
                return true;
            }
        }
    } else {
        if (dur >= (int64_t)f->debounce_us) {
            f->stable = false;
        }
        if (dur >= (int64_t)f->rearm_us) {
            f->armed = true;
        }
    }
    return false;
}
