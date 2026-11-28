/*
 * A consumer IR carrier out of an IrDA SIR port.
 *
 * SIR sends each byte as 10 bit slots (start, 8 data bits LSB first, stop)
 * and lights the LED for a short pulse in every slot holding a 0. With the
 * bit rate set near the carrier frequency, each slot is one carrier cycle:
 * a mark is 0 bits, a space is 1 bits. The start slot of every byte always
 * pulses and the stop slot never does, so a space carries a faint rate/10
 * pulse train and a mark misses one pulse in ten; IR receivers tolerate both.
 *
 * As OptimizeIR's IR blaster (Dakota Thorpe) sends a frame: every mark is a
 * whole number of carrier cycles, as receivers count them, and starts at the
 * slot of its absolute time in the frame, so rounding never adds up from one
 * mark to the next; the spaces take up the rest.
 *
 * Copyright 2026 quatric
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>

#include "ir_platform.h"

size_t ir_sir_encode(const uint32_t *timings, size_t count, uint32_t rate,
                     uint32_t carrier, uint8_t *out, size_t max)
{
    if (!timings || !count || !rate)
        return 0;
    if (!carrier)
        carrier = rate;

    /* the slots each mark covers: [start, start + cycles) */
    uint64_t at = 0, last = 0; /* microseconds from the frame's start; the end slot of the last mark */
    for (size_t i = 0; i < count; i++) {
        if (i % 2 == 0) {
            uint64_t start = (at * rate + 500000) / 1000000;
            uint64_t cycles = ((uint64_t)timings[i] * carrier + 500000) / 1000000;
            if (start + cycles > last)
                last = start + cycles;
        }
        at += timings[i];
    }
    uint64_t total = (at * rate + 999999) / 1000000;
    if (total < last)
        total = last;
    size_t bytes = (size_t)((total + 9) / 10);
    if (!bytes || bytes > max)
        return 0;

    memset(out, 0xFF, bytes); /* dark */
    at = 0;
    for (size_t i = 0; i < count; i++) {
        if (i % 2 == 0) {
            uint64_t start = (at * rate + 500000) / 1000000;
            uint64_t cycles = ((uint64_t)timings[i] * carrier + 500000) / 1000000;
            for (uint64_t s = start; s < start + cycles; s++) {
                unsigned k = (unsigned)(s % 10);
                if (k >= 1 && k <= 8)
                    out[s / 10] &= (uint8_t)~(1u << (k - 1)); /* lit */
            }
        }
        at += timings[i];
    }
    return bytes;
}
