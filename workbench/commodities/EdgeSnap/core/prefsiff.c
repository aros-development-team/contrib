/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 */

#include "prefsiff.h"

static void pi_id(char *p, const char *id)
{
    p[0] = id[0];
    p[1] = id[1];
    p[2] = id[2];
    p[3] = id[3];
}

/* IFF is big-endian whatever the processor: byte by byte, no casts. */
static void pi_put32(char *p, unsigned long v)
{
    p[0] = (char)((v >> 24) & 0xff);
    p[1] = (char)((v >> 16) & 0xff);
    p[2] = (char)((v >> 8) & 0xff);
    p[3] = (char)(v & 0xff);
}

static unsigned long pi_get32(const char *p)
{
    const unsigned char *u = (const unsigned char *)p;

    return ((unsigned long)u[0] << 24) | ((unsigned long)u[1] << 16) |
           ((unsigned long)u[2] << 8) | (unsigned long)u[3];
}

static int pi_is(const char *p, const char *id)
{
    return p[0] == id[0] && p[1] == id[1] && p[2] == id[2] && p[3] == id[3];
}

int es_prefs_iff_wrap(const char *text, int len, char *out, int size)
{
    int pad, total, i;
    char *p;

    if (len < 0 || size < 0) {
        return -1;
    }
    pad = len & 1;
    total = 12 + 14 + 8 + len + pad;
    if (total > size) {
        return -1;
    }
    p = out;
    pi_id(p, "FORM");
    pi_put32(p + 4, (unsigned long)(total - 8));
    pi_id(p + 8, "PREF");
    p += 12;
    /* PRHD: struct PrefHeader, version 0, type 0, flags 0. */
    pi_id(p, "PRHD");
    pi_put32(p + 4, 6UL);
    for (i = 8; i < 14; i++) {
        p[i] = 0;
    }
    p += 14;
    pi_id(p, "ESNP");
    pi_put32(p + 4, (unsigned long)len);
    p += 8;
    for (i = 0; i < len; i++) {
        p[i] = text[i];
    }
    if (pad) {
        p[len] = 0;
    }
    return total;
}

const char *es_prefs_iff_text(const char *buf, int len, int *textlen)
{
    unsigned long form, size;
    int at, end;

    if (len < 4 || !pi_is(buf, "FORM")) {
        *textlen = len;
        return buf;
    }
    *textlen = 0;
    if (len < 12 || !pi_is(buf + 8, "PREF")) {
        return 0;
    }
    form = pi_get32(buf + 4);
    end = len;
    if (form < (unsigned long)(len - 8)) {
        end = (int)form + 8;
    }
    at = 12;
    while (at + 8 <= end) {
        size = pi_get32(buf + at + 4);
        if (size > (unsigned long)(end - at - 8)) {
            size = (unsigned long)(end - at - 8);
        }
        if (pi_is(buf + at, "ESNP")) {
            *textlen = (int)size;
            return buf + at + 8;
        }
        at += 8 + (int)size + (int)(size & 1);
    }
    return 0;
}
