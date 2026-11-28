/*
 * The device database (irdb.dat, or irdb.xml in WiiIR's schema), read one
 * device at a time.
 * Shared, unchanged, between libwiiir and libwiiuir.
 *
 * Based on WiiIR by Dakota Thorpe, used with permission.
 * Copyright 2025 Dakota Thorpe
 * Copyright 2026 quatric
 * SPDX-License-Identifier: Apache-2.0
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zlib.h>

#include "ir_platform.h"

#define CHUNK 65536
#define DEVICE_MAX (16 << 20) /* a sane size for one <DeviceEntry> */

/* A window over a file (or a buffer, f == NULL) that tags are read from. */
typedef struct {
    FILE *f;
    char *buf;
    size_t len, pos;
    long base; /* file offset of buf[0] */
} reader;

/* At least `need` unread bytes, reading more as needed; false at the end. */
static bool avail(reader *r, size_t need)
{
    while (r->len - r->pos < need) {
        if (!r->f)
            return false;
        memmove(r->buf, r->buf + r->pos, r->len - r->pos);
        r->base += r->pos;
        r->len -= r->pos;
        r->pos = 0;
        size_t got = fread(r->buf + r->len, 1, CHUNK - r->len, r->f);
        if (!got)
            return false;
        r->len += got;
    }
    return true;
}

/* The next tag's contents (between < and >, cut to `max`), skipping
 * comments; `end` is the offset just past it. False at the end. */
static bool next_tag(reader *r, char *tag, size_t max, long *start, long *end)
{
    for (;;) {
        for (;;) {
            if (!avail(r, 1))
                return false;
            char *lt = memchr(r->buf + r->pos, '<', r->len - r->pos);
            if (lt) {
                r->pos = lt - r->buf;
                break;
            }
            r->pos = r->len;
        }
        *start = r->base + r->pos;
        if (avail(r, 4) && !memcmp(r->buf + r->pos, "<!--", 4)) {
            r->pos += 4;
            for (;;) {
                if (!avail(r, 3))
                    return false;
                if (!memcmp(r->buf + r->pos, "-->", 3))
                    break;
                r->pos++;
            }
            r->pos += 3;
            continue;
        }
        r->pos++;
        size_t n = 0;
        char quote = 0;
        for (;;) {
            if (!avail(r, 1))
                return false;
            char c = r->buf[r->pos++];
            if (quote) {
                if (c == quote)
                    quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
            if (n + 1 < max)
                tag[n++] = c;
        }
        tag[n] = 0;
        *end = r->base + r->pos;
        return true;
    }
}

static bool is(const char *tag, const char *name)
{
    size_t n = strlen(name);
    return !strncmp(tag, name, n) && (!tag[n] || isspace((unsigned char)tag[n]) || tag[n] == '/');
}

/* XML text with its entities resolved, into out (cut to size). */
static void decode(const char *s, size_t len, char *out, size_t size)
{
    static const struct { const char *name; char c; } ent[] = {
        {"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"quot;", '"'}, {"apos;", '\''},
    };
    size_t n = 0;
    for (size_t i = 0; i < len && n + 1 < size;) {
        if (s[i] != '&') {
            out[n++] = s[i++];
            continue;
        }
        bool done = false;
        for (size_t e = 0; e < sizeof ent / sizeof ent[0] && !done; e++) {
            size_t el = strlen(ent[e].name);
            if (i + 1 + el <= len && !strncmp(s + i + 1, ent[e].name, el)) {
                out[n++] = ent[e].c;
                i += 1 + el;
                done = true;
            }
        }
        if (!done && i + 2 < len && s[i + 1] == '#') {
            char *endp;
            bool hex = s[i + 2] == 'x' || s[i + 2] == 'X';
            unsigned long cp = strtoul(s + i + (hex ? 3 : 2), &endp, hex ? 16 : 10);
            if (endp < s + len && *endp == ';' && cp && cp < 0x110000 && n + 5 < size) {
                if (cp < 0x80) {
                    out[n++] = cp;
                } else if (cp < 0x800) {
                    out[n++] = 0xC0 | cp >> 6;
                    out[n++] = 0x80 | (cp & 0x3F);
                } else if (cp < 0x10000) {
                    out[n++] = 0xE0 | cp >> 12;
                    out[n++] = 0x80 | (cp >> 6 & 0x3F);
                    out[n++] = 0x80 | (cp & 0x3F);
                } else {
                    out[n++] = 0xF0 | cp >> 18;
                    out[n++] = 0x80 | (cp >> 12 & 0x3F);
                    out[n++] = 0x80 | (cp >> 6 & 0x3F);
                    out[n++] = 0x80 | (cp & 0x3F);
                }
                i = endp + 1 - s;
                done = true;
            }
        }
        if (!done)
            out[n++] = s[i++];
    }
    out[n] = 0;
}

/* An attribute's value; false when the tag has none. */
static bool attr(const char *tag, const char *key, char *out, size_t size)
{
    const char *p = tag;
    while (*p && !isspace((unsigned char)*p))
        p++;
    for (;;) {
        while (isspace((unsigned char)*p))
            p++;
        const char *name = p;
        while (*p && *p != '=' && !isspace((unsigned char)*p) && *p != '/')
            p++;
        size_t nlen = p - name;
        while (isspace((unsigned char)*p))
            p++;
        if (*p != '=')
            return false;
        p++;
        while (isspace((unsigned char)*p))
            p++;
        char q = *p;
        if (q != '"' && q != '\'')
            return false;
        const char *v = ++p;
        while (*p && *p != q)
            p++;
        if (!*p)
            return false;
        if (nlen == strlen(key) && !strncmp(name, key, nlen)) {
            decode(v, p - v, out, size);
            return true;
        }
        p++;
    }
}

/* `p` (malloc'd) is freed by IR_DbFree; NULL if it cannot be kept. */
static char *keep(ir_db *db, char *p)
{
    if (p && (db->owned_count & (db->owned_count - 1)) == 0) { /* grow at powers of two */
        char **o = realloc(db->owned, (db->owned_count ? db->owned_count * 2 : 16) * sizeof *o);
        if (!o)
            return free(p), NULL;
        db->owned = o;
    }
    if (p)
        db->owned[db->owned_count++] = p;
    return p;
}

static char *own(ir_db *db, const char *s)
{
    return keep(db, strdup(s));
}

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

#define DAT_RECORD 28

#define DAT_CODES_PER_BLOCK 256

/* What IR_DbLoad needs of a version 2 or 3 irdb.dat: its blocks and its button names. */
typedef struct {
    uint32_t version, nblocks, ncodeblocks, nnames;
    unsigned char *blocks;      /* 12 bytes a block (the set blocks, then version 3's code blocks): offset, packed size, size */
    const char **names;
} dat2;

/* Makes room for `n` more devices (a power of two, as IR_DbAdd's XML reader grows it). */
static bool room(ir_db *db, size_t n)
{
    size_t cap = 64;
    while (cap < db->count + n + 1)
        cap *= 2;
    ir_db_device *d = realloc(db->devices, cap * sizeof *d);
    if (d)
        db->devices = d;
    return d != NULL;
}

/* Versions 2 and 3 (tools/irdb_harmony.py): `h` holds the version, the meta's packed size and size. */
static int add_dat2(ir_db *db, FILE *f, const unsigned char *h)
{
    unsigned char nb[8];
    uint32_t version = be32(h), packed = be32(h + 4), size = be32(h + 8);
    if (fread(nb, 1, version == 3 ? 8 : 4, f) != (version == 3 ? 8u : 4u) || !packed || packed > (64u << 20) ||
        size < 20 || size > (64u << 20))
        return -1;
    uint32_t nblocks = be32(nb), ncode = version == 3 ? be32(nb + 4) : 0, all = nblocks + ncode;
    dat2 *x = nblocks && nblocks < 1000000 && ncode < 1000000 && (version == 2 || ncode) ? calloc(1, sizeof *x) : NULL;
    unsigned char *z = x ? malloc(packed) : NULL, *m = z ? malloc(size + 1) : NULL;
    if (x) x->blocks = malloc((size_t)all * 12);
    uLongf len = size;
    bool ok = m && x->blocks && fread(x->blocks, 12, all, f) == all && fread(z, 1, packed, f) == packed &&
              uncompress(m, &len, z, packed) == Z_OK && len == size;
    free(z);
    const char **cats = NULL, **makers = NULL;
    uint32_t nc = 0, nm = 0, nn = 0, nd = 0, ns = 0;
    if (ok) {
        m[size] = 0;
        nc = be32(m), nm = be32(m + 4), nn = be32(m + 8), nd = be32(m + 12), ns = be32(m + 16);
        ok = nc && nc < 65536 && nm < 65536 && nn < 1000000 && nd && nd < 4000000 && ns < 4000000 &&
             (cats = malloc(nc * sizeof *cats)) && (makers = malloc((nm + 1) * sizeof *makers)) &&
             (x->names = malloc((nn + 1) * sizeof *x->names)) && room(db, nd);
    }
    const unsigned char *p = m + 20, *end = m + size;
    for (uint32_t i = 0; ok && i < nc + nm + nn; i++) {   /* the names, one after another */
        const char *s = (const char *)p;
        p += strlen(s) + 1;
        ok = p <= end;
        if (i < nc) cats[i] = s;
        else if (i < nc + nm) makers[i - nc] = s;
        else x->names[i - nc - nm] = s;
    }
    const unsigned char *dev = p;
    for (uint32_t i = 0; ok && i < nd; i++) {             /* skip to the code sets */
        p += 10;
        ok = p < end;
        if (ok) p += strlen((const char *)p) + 1;
    }
    const unsigned char *sets = p;
    ok = ok && (size_t)(end - sets) >= (size_t)ns * 8;
    for (uint32_t i = 0; ok && i < nd; i++) {
        uint32_t c = (uint32_t)dev[0] << 8 | dev[1], k = (uint32_t)dev[2] << 8 | dev[3], set = be32(dev + 4);
        ok = c < nc && k < nm && set < ns && be32(sets + 8 * set) < nblocks;
        if (!ok) break;
        ir_db_device *e = &db->devices[db->count + i];
        memset(e, 0, sizeof *e);
        e->category = cats[c];
        e->manufacturer = makers[k];
        e->buttons = (uint32_t)dev[8] << 8 | dev[9];
        e->name = (const char *)dev + 10;
        e->file = db->file_count;
        e->format = 2;
        e->start = be32(sets + 8 * set);       /* its block */
        e->end = be32(sets + 8 * set + 4);     /* where in the block */
        dev += 10 + strlen(e->name) + 1;
    }
    free(cats);
    free(makers);
    if (ok && keep(db, (char *)m)) {
        x->version = version;
        x->nblocks = nblocks;
        x->ncodeblocks = ncode;
        x->nnames = nn;
        db->extra[db->file_count] = x;
        db->count += nd;
        return 0;
    }
    if (!ok) free(m);
    if (x) free(x->blocks), free(x->names);
    free(x);
    return -1;
}

/* irdb.dat's index (see ir_wii.h / ir_wiiu.h); `f` is past the magic. */
static int add_dat(ir_db *db, FILE *f)
{
    unsigned char h[12];
    if (fread(h, 1, sizeof h, f) != sizeof h)
        return -1;
    if (be32(h) == 2 || be32(h) == 3)
        return add_dat2(db, f, h);
    if (be32(h) != 1)
        return -1;
    uint32_t n = be32(h + 4), bytes = be32(h + 8);
    if (!n || n > 1000000 || !bytes || bytes > (16u << 20))
        return -1;
    unsigned char *rec = malloc((size_t)n * DAT_RECORD);
    char *strs = malloc(bytes + 1);
    size_t cap = 64;
    while (cap < db->count + n + 1) /* a power of two, as IR_DbAdd's XML reader grows it */
        cap *= 2;
    ir_db_device *d = rec && strs ? realloc(db->devices, cap * sizeof *d) : NULL;
    if (d)
        db->devices = d;
    if (!d || fread(rec, DAT_RECORD, n, f) != n || fread(strs, 1, bytes, f) != bytes) {
        free(rec);
        free(strs);
        return -1;
    }
    strs[bytes] = 0;
    for (uint32_t i = 0; i < n; i++) {
        const unsigned char *r = rec + (size_t)i * DAT_RECORD;
        if (be32(r) >= bytes || be32(r + 4) >= bytes || be32(r + 8) >= bytes) {
            free(rec);
            free(strs);
            return -1;
        }
        ir_db_device *e = &d[db->count + i];
        memset(e, 0, sizeof *e);
        e->manufacturer = strs + be32(r);
        e->category = strs + be32(r + 4);
        e->name = strs + be32(r + 8);
        e->buttons = be32(r + 12);
        e->file = db->file_count;
        e->format = 1;
        e->start = be32(r + 16);
        e->end = e->start + (long)be32(r + 20);
        e->size = be32(r + 24);
    }
    free(rec);
    if (!keep(db, strs))
        return -1;
    db->count += n;
    return 0;
}

int IR_DbAdd(ir_db *db, const char *path)
{
    if (!db || !path || db->file_count >= IR_DB_MAX_FILES)
        return -1;
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    char magic[4];
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "IRDB", 4)) {
        int ret = add_dat(db, f);
        fclose(f);
        if (ret || !(db->files[db->file_count] = strdup(path)))
            return -1;
        db->file_count++;
        return 0;
    }
    rewind(f);
    reader r = {f, malloc(CHUNK), 0, 0, 0};
    if (!r.buf) {
        fclose(f);
        return -1;
    }

    /* categories are few: reuse the strings of the ones already seen */
    const char *cats[256];
    size_t ncats = 0;
    for (size_t i = 0; i < db->count; i++) {
        size_t c = 0;
        while (c < ncats && cats[c] != db->devices[i].category)
            c++;
        if (c == ncats && ncats < 256)
            cats[ncats++] = db->devices[i].category;
    }

    char tag[1024], val[256];
    long start, end;
    const char *maker = NULL;
    ir_db_device cur;
    bool in_device = false, err = false;
    size_t before = db->count;
    while (!err && next_tag(&r, tag, sizeof tag, &start, &end)) {
        if (is(tag, "Manufacturer")) {
            maker = own(db, attr(tag, "name", val, sizeof val) ? val : "Unknown");
            err = !maker;
        } else if (is(tag, "DeviceEntry") && tag[strlen(tag) - 1] != '/') {
            memset(&cur, 0, sizeof cur);
            cur.manufacturer = maker ? maker : (maker = own(db, "Unknown"));
            cur.name = own(db, attr(tag, "name", val, sizeof val) ? val : "Unnamed");
            if (!attr(tag, "category", val, sizeof val) || !val[0])
                strcpy(val, "Other");
            size_t c = 0;
            while (c < ncats && strcasecmp(cats[c], val))
                c++;
            cur.category = c < ncats ? cats[c] : own(db, val);
            if (c == ncats && ncats < 256 && cur.category)
                cats[ncats++] = cur.category;
            cur.file = db->file_count;
            cur.start = start;
            err = !cur.manufacturer || !cur.name || !cur.category;
            in_device = true;
        } else if (in_device && is(tag, "ButtonEntry")) {
            cur.buttons++;
        } else if (in_device && is(tag, "/DeviceEntry")) {
            in_device = false;
            cur.end = end;
            if ((db->count & (db->count - 1)) == 0) {
                ir_db_device *d = realloc(db->devices, (db->count ? db->count * 2 : 64) * sizeof *d);
                if (!d) {
                    err = true;
                    break;
                }
                db->devices = d;
            }
            db->devices[db->count++] = cur;
        }
    }
    free(r.buf);
    fclose(f);

    if (err || db->count == before || !(db->files[db->file_count] = strdup(path))) {
        db->count = before;
        return -1;
    }
    db->file_count++;
    return 0;
}

void IR_DbFree(ir_db *db)
{
    if (!db)
        return;
    for (size_t i = 0; i < db->owned_count; i++)
        free(db->owned[i]);
    for (int i = 0; i < db->file_count; i++) {
        free(db->files[i]);
        dat2 *x = db->extra[i];
        if (x) free(x->blocks), free(x->names), free(x);
    }
    free(db->owned);
    free(db->devices);
    memset(db, 0, sizeof *db);
}

int IR_DbFind(const ir_db *db, const char *category, const char *manufacturer, const char *name)
{
    for (size_t i = 0; db && name && i < db->count; i++) {
        const ir_db_device *d = &db->devices[i];
        if (!strcasecmp(d->name, name) && (!manufacturer || !strcasecmp(d->manufacturer, manufacturer)) &&
            (!category || !strcasecmp(d->category, category)))
            return (int)i;
    }
    return -1;
}

/* Whitespace-separated numbers in `base` (0: decimal or 0x hex); the count, or -1. */
static long numbers(const char *s, int base, uint32_t **out)
{
    long n = 0;
    for (const char *p = s; *p;) {
        while (isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        n++;
        while (*p && !isspace((unsigned char)*p))
            p++;
    }
    *out = n ? malloc(n * sizeof **out) : NULL;
    if (n && !*out)
        return -1;
    char *end;
    for (long i = 0; i < n; i++, s = end)
        (*out)[i] = strtoul(s, &end, base);
    return n;
}

/* <Data> into a signal: Flipper "Proto:address,command", Pronto "RAW:...",
 * or microsecond timings with a frequency attribute. */
static bool parse_data(const char *tag, const char *text, ir_signal *s)
{
    char v[32];
    while (isspace((unsigned char)*text))
        text++;
    if (attr(tag, "frequency", v, sizeof v)) {
        s->protocol = IR_PROTO_RAW;
        s->frequency = strtoul(v, NULL, 10);
        s->duty_cycle = attr(tag, "duty", v, sizeof v) ? strtof(v, NULL) : 0.33f;
        long n = numbers(text, 10, &s->timings);
        s->count = n > 0 ? n : 0;
        return n > 0;
    }
    if (!strncasecmp(text, "RAW:", 4)) {
        uint32_t *words;
        long n = numbers(text + 4, 16, &words);
        if (n < 4)
            return free(words), false;
        uint16_t *pronto = malloc(n * sizeof *pronto);
        s->timings = malloc(n * sizeof *s->timings);
        for (long i = 0; pronto && i < n; i++)
            pronto[i] = words[i];
        s->count = pronto && s->timings ? IR_ProntoToTimings(pronto, n, s->timings, n, &s->frequency) : 0;
        free(words);
        free(pronto);
        s->protocol = IR_PROTO_RAW;
        s->duty_cycle = 0.33f;
        return s->count > 0;
    }
    const char *colon = strchr(text, ':');
    if (!colon || colon - text >= 16)
        return false;
    char name[16];
    memcpy(name, text, colon - text);
    name[colon - text] = 0;
    int proto = IR_ProtocolFromName(name);
    char *end;
    s->address = strtoul(colon + 1, &end, 0);
    while (isspace((unsigned char)*end))
        end++;
    if (proto < 0 || proto == IR_PROTO_RAW || *end != ',')
        return false;
    s->command = strtoul(end + 1, NULL, 0);
    s->protocol = (ir_protocol)proto;
    return true;
}

static bool uvarint(const unsigned char **p, const unsigned char *end, uint32_t *v)
{
    *v = 0;
    for (int shift = 0; *p < end && shift < 35; shift += 7) {
        unsigned char c = *(*p)++;
        *v |= (uint32_t)(c & 0x7F) << shift;
        if (!(c & 0x80))
            return true;
    }
    return false;
}

/* Block `i` of a version 2 / 3 irdb.dat, inflated (malloc'd, its size in *size); NULL on failure. */
static unsigned char *dat_block(FILE *f, const dat2 *x, uint32_t i, uint32_t *size)
{
    const unsigned char *b = x->blocks + 12 * i;
    uint32_t at = be32(b), packed = be32(b + 4);
    *size = be32(b + 8);
    if (!packed || packed > DEVICE_MAX || !*size || *size > DEVICE_MAX)
        return NULL;
    unsigned char *z = f ? malloc(packed) : NULL, *raw = z ? malloc(*size) : NULL;
    uLongf len = *size;
    bool ok = raw && !fseek(f, at, SEEK_SET) && fread(z, 1, packed, f) == packed &&
              uncompress(raw, &len, z, packed) == Z_OK && len == *size;
    free(z);
    if (!ok)
        free(raw);
    return ok ? raw : NULL;
}

/* One button's code (frequency word, timings count, timings) at *p, into `s` (NULL: just step over it). */
static bool dat_code(const unsigned char **p, const unsigned char *end, ir_signal *s)
{
    uint32_t freq, count, v;
    if (!uvarint(p, end, &freq) || !freq || freq >= 65536 || !uvarint(p, end, &count) || !count || count > 4096 ||
        (s && !(s->timings = malloc(count * sizeof *s->timings))))
        return false;
    double unit = freq * 0.241246; /* microseconds per carrier cycle, as in Pronto */
    for (uint32_t k = 0; k < count; k++) {
        if (!uvarint(p, end, &v))
            return false;
        if (s)
            s->timings[k] = (uint32_t)(v * unit + 0.5);
    }
    if (!s)
        return true;
    s->protocol = IR_PROTO_RAW;
    s->frequency = (uint32_t)(1000000.0 / unit + 0.5);
    s->count = count;
    return true;
}

/* A version 2 / 3 device: its set's block, then (version 3) the code blocks its buttons use, each inflated once. */
static int load_dat2(const ir_db *db, const ir_db_device *d, ir_remote *remote)
{
    const dat2 *x = db->extra[d->file];
    uint32_t size = 0, n = 0;
    FILE *f = x && d->start >= 0 && (uint32_t)d->start < x->nblocks ? fopen(db->files[d->file], "rb") : NULL;
    unsigned char *raw = f ? dat_block(f, x, d->start, &size) : NULL;
    const unsigned char *p = raw ? raw + d->end : NULL, *end = raw + size;
    bool ok = raw && (uint32_t)d->end < size && uvarint(&p, end, &n) && n && n < 65536 &&
              (remote->signals = calloc(n, sizeof *remote->signals));
    if (ok)
        remote->count = n;          /* so a failure part way frees every signal */
    uint32_t *code = ok && x->version == 3 ? malloc(n * sizeof *code) : NULL;
    ok = ok && (x->version == 2 || code);
    for (uint32_t i = 0, c = 0; ok && i < n; i++) {
        uint32_t name, zz;
        ir_signal *s = &remote->signals[i];
        ok = uvarint(&p, end, &name) && name < x->nnames;
        if (ok && x->version == 3) {
            ok = uvarint(&p, end, &zz);
            c += zz & 1 ? ~(zz >> 1) : zz >> 1;      /* zigzag: the difference from the button before */
            code[i] = c;
            ok = ok && c / DAT_CODES_PER_BLOCK < x->ncodeblocks;
        } else if (ok) {
            ok = dat_code(&p, end, s);
        }
        if (ok)
            snprintf(s->name, sizeof s->name, "%s", x->names[name]);
    }
    free(raw);
    /* version 3: walk each code block the set uses once, filling every button whose code is in it */
    for (uint32_t i = 0; ok && code && i < n; i++) {
        if (remote->signals[i].timings)
            continue;
        uint32_t blk = code[i] / DAT_CODES_PER_BLOCK;
        unsigned char *cb = dat_block(f, x, x->nblocks + blk, &size);
        const unsigned char *q = cb, *qend = cb + size;
        ok = cb != NULL;
        for (uint32_t k = 0; ok && k < DAT_CODES_PER_BLOCK && q < qend; k++) {
            const unsigned char *here = q;
            ok = dat_code(&q, qend, NULL);          /* steps over code k */
            for (uint32_t j = i; ok && j < n; j++)
                if (code[j] == blk * DAT_CODES_PER_BLOCK + k && !remote->signals[j].timings) {
                    const unsigned char *r = here;
                    ok = dat_code(&r, qend, &remote->signals[j]);
                }
        }
        ok = ok && remote->signals[i].timings;
        free(cb);
    }
    free(code);
    if (f)
        fclose(f);
    if (!ok) {
        IR_FreeRemote(remote);
        return -1;
    }
    return 0;
}

int IR_DbLoad(const ir_db *db, size_t index, ir_remote *remote)
{
    if (!remote)
        return -1;
    memset(remote, 0, sizeof *remote);
    if (!db || index >= db->count)
        return -1;
    const ir_db_device *d = &db->devices[index];
    if (d->format == 2)
        return load_dat2(db, d, remote);
    long size = d->end - d->start;
    if (size <= 0 || size > DEVICE_MAX || (d->format == 1 && (!d->size || d->size > DEVICE_MAX)))
        return -1;
    FILE *f = fopen(db->files[d->file], "rb");
    char *data = f ? malloc(size) : NULL;
    bool ok = data && !fseek(f, d->start, SEEK_SET) && fread(data, 1, size, f) == (size_t)size;
    if (f)
        fclose(f);
    if (!ok) {
        free(data);
        return -1;
    }
    if (d->format == 1) { /* irdb.dat: Flipper .ir text, deflated */
        uLongf len = d->size;
        char *text = malloc(len + 1);
        ok = text && uncompress((Bytef *)text, &len, (const Bytef *)data, size) == Z_OK && len == d->size;
        free(data);
        if (ok)
            text[len] = 0;
        int ret = ok ? IR_ParseRemote(text, remote) : -1;
        free(text);
        return ret;
    }

    reader r = {NULL, data, size, 0, d->start};
    char tag[1024], *text = NULL;
    long start, end;
    ir_signal cur;
    bool in_button = false, have = false, err = false;
    while (!err && next_tag(&r, tag, sizeof tag, &start, &end)) {
        if (is(tag, "ButtonEntry")) {
            if (have)
                free(cur.timings);
            memset(&cur, 0, sizeof cur);
            attr(tag, "name", cur.name, sizeof cur.name);
            in_button = true;
            have = false;
        } else if (in_button && is(tag, "Data") && tag[strlen(tag) - 1] != '/') {
            char *lt = memchr(r.buf + r.pos, '<', r.len - r.pos);
            size_t len = lt ? (size_t)(lt - (r.buf + r.pos)) : r.len - r.pos;
            free(text);
            text = malloc(len + 1);
            if (!text) {
                err = true;
                break;
            }
            decode(r.buf + r.pos, len, text, len + 1);
            if (have)
                free(cur.timings);
            cur.timings = NULL;
            have = parse_data(tag, text, &cur);
            if (!have) {
                free(cur.timings);
                cur.timings = NULL;
            }
        } else if (in_button && is(tag, "/ButtonEntry")) {
            in_button = false;
            if (!have || !cur.name[0]) {
                free(cur.timings);
                have = false;
                continue;
            }
            ir_signal *list = realloc(remote->signals, (remote->count + 1) * sizeof *list);
            if (!list) {
                err = true;
                break;
            }
            remote->signals = list;
            remote->signals[remote->count++] = cur;
            have = false;
        }
    }
    if (have)
        free(cur.timings);
    free(text);
    free(data);
    if (err || !remote->count) {
        IR_FreeRemote(remote);
        return -1;
    }
    return 0;
}
