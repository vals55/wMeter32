// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
/* Тест автомата геркона на ПК: gcc -I components/water_counter/include test/test_reed_fsm.c components/water_counter/reed_fsm.c -o t && ./t */
#include <stdio.h>
#include "reed_fsm.h"

static reed_fsm_t f;
static int64_t t;
static int fails;

static int run(int closed, int ms) {
    int c = 0;
    for (int i = 0; i < ms / 5; i++) {
        t += 5000;
        c += reed_fsm_step(&f, closed, t);
    }
    return c;
}

static void check(const char *name, int got, int want) {
    printf("%-34s %d (want %d) %s\n", name, got, want, got == want ? "OK" : "FAIL");
    if (got != want) {
        fails++;
    }
}

int main(void) {
    reed_fsm_init(&f, 1, 0, 30, 150);
    check("boot closed, stays 1 min", run(1, 60000), 0);
    int n = run(0, 1000) + run(1, 60000);
    check("open, close, stays closed", n, 1);
    n = run(0, 1000) + run(1, 10) + run(0, 10) + run(1, 10) + run(0, 10) + run(1, 2000);
    check("bounce on closing", n, 1);
    n = 0;
    for (int i = 0; i < 10; i++) {
        n += run(0, 80) + run(1, 80);
    }
    check("jitter at zone boundary", n, 0);
    n = run(0, 1000) + run(1, 500);
    check("next real pulse", n, 1);
    reed_fsm_init(&f, 1, t, 30, 150);
    n = run(1, 5000) + run(0, 500) + run(1, 500);
    check("reboot while closed", n, 1);
    reed_fsm_init(&f, 0, t, 30, 150);
    check("boot open, fast close", run(0, 100) + run(1, 500), 0);
    reed_fsm_init(&f, 0, t, 30, 150);
    run(0, 1000);
    check("5 ms spike", run(1, 5) + run(0, 1000), 0);
    return fails ? 1 : 0;
}
