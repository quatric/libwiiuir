/*
 * Host test of the IrDA SIR carrier bytes.
 *
 * Copyright 2026-2027 quatric
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>

#include "ir_platform.h"

/* Is slot s lit when the port sends these bytes? (start pulses, stop dark, 0 bits pulse) */
static bool lit(const uint8_t *b, size_t s)
{
    size_t k = s % 10;
    return k == 0 || (k < 9 && !(b[s / 10] >> (k - 1) & 1));
}

int main(void)
{
    uint8_t out[4096];
    const uint32_t rate = 38400, carrier = 38000;

    /* NEC-like: 9 ms mark, 4.5 ms space, 560 us mark */
    uint32_t t[] = {9000, 4500, 560};
    size_t n = ir_sir_encode(t, 3, rate, carrier, out, sizeof out);
    assert(n == (14060ull * rate / 1000000 + 9) / 10);

    /* marks: whole carrier cycles (342 and 21), each from the slot of its own start time */
    const size_t m1 = 342, s2 = 518, m2 = 21; /* 9000 us x 38 kHz; 13500 us x 38.4 kHz; 560 us x 38 kHz */
    for (size_t s = 0; s < n * 10; s++) {
        if (s % 10 == 0 || s % 10 == 9) continue;
        bool mark = s < m1 || (s >= s2 && s < s2 + m2);
        assert(lit(out, s) == mark);
    }
    /* the mark is 0 bytes, the space 0xFF */
    assert(out[0] == 0x00 && out[10] == 0x00 && out[40] == 0xFF);

    /* many short marks: no drift, the 100th still starts at its own time */
    uint32_t many[199];
    for (int i = 0; i < 199; i++)
        many[i] = 560;
    n = ir_sir_encode(many, 199, rate, carrier, out, sizeof out);
    size_t start99 = (size_t)((198ull * 560 * rate + 500000) / 1000000);
    assert(start99 % 10 == 0 || start99 % 10 == 9 || lit(out, start99));
    assert(start99 < 1 || start99 % 10 == 0 || (start99 - 1) % 10 == 9 || (start99 - 1) % 10 == 0 ||
           !lit(out, start99 - 1));

    assert(ir_sir_encode(t, 3, rate, carrier, out, 10) == 0); /* does not fit */
    assert(ir_sir_encode(t, 0, rate, carrier, out, sizeof out) == 0);
    puts("ok");
    return 0;
}
