/*
 * Writes irdb.dat (see ir_wii.h / ir_wiiu.h) from a Flipper-IRDB checkout
 * (host tool):
 *   make irdb IRDB=path/to/Flipper-IRDB      -> irdb.dat
 *
 * Folders are Category/Manufacturer/Device.ir; deeper folders become part of
 * the device's name. _Converted_ (remotes converted from other databases) is
 * filed under the category "Converted", by the folder holding each file.
 *
 * Copyright 2026 quatric
 * SPDX-License-Identifier: Apache-2.0
 */
#define _XOPEN_SOURCE 700
#include <ftw.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#include "ir_platform.h"

int IR_SendTimings(uint32_t frequency, float duty_cycle, const uint32_t *timings, size_t count)
{
    (void)frequency, (void)duty_cycle, (void)timings, (void)count;
    return -1;
}

typedef struct {
    char *path, *category, *maker, *name;
} entry;

static entry *list;
static size_t count, cap;
static size_t root_len;

static int add(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    (void)st, (void)ftw;
    size_t len = strlen(path);
    if (type != FTW_F || len < 4 || strcmp(path + len - 3, ".ir") || strstr(path, "/.git/"))
        return 0;
    char rel[1024];
    snprintf(rel, sizeof rel, "%s", path + root_len + (path[root_len] == '/'));
    rel[strlen(rel) - 3] = 0;

    char *parts[32];
    int n = 0;
    for (char *p = strtok(rel, "/"); p && n < 32; p = strtok(NULL, "/"))
        parts[n++] = p;
    if (n < 2)
        return 0;

    entry e = {strdup(path), NULL, NULL, NULL};
    char name[1024] = "";
    if (!strcmp(parts[0], "_Converted_")) {
        e.category = strdup("Converted");
        /* a single letter is an alphabetical folder, not a manufacturer */
        bool folder = n >= 3 && strlen(parts[n - 2]) > 1;
        e.maker = strdup(folder ? parts[n - 2] : "Various");
        snprintf(name, sizeof name, "%s", parts[n - 1]);
    } else {
        e.category = strdup(parts[0]);
        e.maker = strdup(n >= 3 ? parts[1] : "Various");
        for (int i = n >= 3 ? 2 : 1; i < n; i++) {
            strncat(name, parts[i], sizeof name - strlen(name) - 2);
            if (i + 1 < n)
                strcat(name, "/");
        }
    }
    e.name = strdup(name);
    if (count == cap) {
        cap = cap ? cap * 2 : 1024;
        list = realloc(list, cap * sizeof *list);
    }
    list[count++] = e;
    return 0;
}

static int by_maker(const void *a, const void *b)
{
    const entry *x = a, *y = b;
    int c = strcasecmp(x->maker, y->maker);
    if (!c)
        c = strcasecmp(x->category, y->category);
    if (!c)
        c = strcasecmp(x->name, y->name);
    return c ? c : strcmp(x->path, y->path);
}

/* growing byte buffer */
typedef struct {
    unsigned char *p;
    size_t len, cap;
} buf;

static void put(buf *b, const void *data, size_t n)
{
    if (b->len + n > b->cap) {
        while (b->len + n > b->cap)
            b->cap = b->cap ? b->cap * 2 : 1 << 16;
        b->p = realloc(b->p, b->cap);
        if (!b->p)
            exit(1);
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
}

static void put32(buf *b, uint32_t v)
{
    unsigned char be[4] = {v >> 24, v >> 16, v >> 8, v};
    put(b, be, 4);
}

static void putf(buf *b, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    put(b, line, n < (int)sizeof line ? (size_t)n : sizeof line - 1);
}

/* offset of `s` in the string table; `last` reuses the previous one when equal
 * (the list is sorted, so a maker's devices are together) */
static uint32_t str(buf *strs, const char *s, uint32_t *last)
{
    if (last && *last != UINT32_MAX && !strcmp((char *)strs->p + *last, s))
        return *last;
    uint32_t at = strs->len;
    put(strs, s, strlen(s) + 1);
    if (last)
        *last = at;
    return at;
}

static bool same(const ir_signal *a, const ir_signal *b)
{
    if (strcmp(a->name, b->name) || a->protocol != b->protocol)
        return false;
    if (a->protocol != IR_PROTO_RAW)
        return a->address == b->address && a->command == b->command;
    return a->frequency == b->frequency && a->count == b->count &&
           !memcmp(a->timings, b->timings, a->count * sizeof *a->timings);
}

/* The remote as Flipper .ir text, the form IR_ParseRemote reads back. A
 * button listed twice with the same code is written once. Returns the
 * buttons written. */
static size_t ir_text(buf *t, const ir_remote *r)
{
    size_t written = 0;
    for (size_t s = 0; s < r->count; s++) {
        const ir_signal *g = &r->signals[s];
        size_t j = 0;
        while (j < s && !same(&r->signals[j], g))
            j++;
        if (j < s)
            continue;
        written++;
        putf(t, "name: %s\n", g->name);
        if (g->protocol == IR_PROTO_RAW) {
            putf(t, "type: raw\nfrequency: %u\nduty_cycle: %g\ndata:", (unsigned)g->frequency,
                 g->duty_cycle > 0.0f ? g->duty_cycle : 0.33f);
            for (size_t i = 0; i < g->count; i++)
                putf(t, " %u", (unsigned)g->timings[i]);
            put(t, "\n", 1);
        } else {
            uint32_t a = g->address, c = g->command;
            putf(t, "type: parsed\nprotocol: %s\naddress: %02X %02X %02X %02X\ncommand: %02X %02X %02X %02X\n",
                 IR_ProtocolName(g->protocol), a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24,
                 c & 255, c >> 8 & 255, c >> 16 & 255, c >> 24);
        }
    }
    return written;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <Flipper-IRDB folder> <irdb.dat>\n", argv[0]);
        return 1;
    }
    root_len = strlen(argv[1]);
    if (nftw(argv[1], add, 32, FTW_PHYS) || !count) {
        fprintf(stderr, "no .ir files under %s\n", argv[1]);
        return 1;
    }
    qsort(list, count, sizeof *list, by_maker);

    buf index = {0}, strs = {0}, data = {0}, text = {0};
    size_t devices = 0, buttons = 0;
    uint32_t maker = UINT32_MAX, cat[256], ncat = 0;
    for (size_t k = 0; k < count; k++) {
        ir_remote r;
        if (IR_LoadRemote(list[k].path, &r))
            continue;
        text.len = 0;
        size_t n = ir_text(&text, &r);
        uLongf packed = compressBound(text.len);
        unsigned char *z = malloc(packed);
        if (!z || compress2(z, &packed, text.p, text.len, 9) != Z_OK)
            return 1;
        put32(&index, str(&strs, list[k].maker, &maker));
        uint32_t c = 0; /* categories are few: one copy of each */
        while (c < ncat && strcmp((char *)strs.p + cat[c], list[k].category))
            c++;
        if (c == ncat && ncat < 256)
            cat[ncat++] = str(&strs, list[k].category, NULL);
        put32(&index, c < ncat ? cat[c] : str(&strs, list[k].category, NULL));
        put32(&index, str(&strs, list[k].name, NULL));
        put32(&index, n);
        put32(&index, data.len); /* made absolute below */
        put32(&index, packed);
        put32(&index, text.len);
        put(&data, z, packed);
        free(z);
        devices++;
        buttons += n;
        IR_FreeRemote(&r);
    }

    /* data offsets: past the header, index and strings */
    uint32_t base = 16 + index.len + strs.len;
    for (size_t at = 16; at < index.len; at += 28) {
        unsigned char *p = index.p + at;
        uint32_t v = ((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]) + base;
        p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v;
    }

    FILE *f = fopen(argv[2], "wb");
    if (!f)
        return 1;
    buf head = {0};
    put(&head, "IRDB", 4);
    put32(&head, 1);
    put32(&head, devices);
    put32(&head, strs.len);
    if (fwrite(head.p, 1, head.len, f) != head.len || fwrite(index.p, 1, index.len, f) != index.len ||
        fwrite(strs.p, 1, strs.len, f) != strs.len || fwrite(data.p, 1, data.len, f) != data.len || fclose(f))
        return 1;
    printf("%zu devices, %zu buttons, %zu bytes\n", devices, buttons, head.len + index.len + strs.len + data.len);
    return 0;
}
