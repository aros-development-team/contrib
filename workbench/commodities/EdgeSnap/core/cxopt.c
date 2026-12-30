/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * cxopt.c - the commodity's own options (see cxopt.h).
 */

#include "cxopt.h"

static int es_cx_blank(int c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int es_cx_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

/* The value of a line whose key is want (lower case, no '_'), past the
 * blanks before it; 0 when the key is another. */
static const char *es_cx_value(const char *line, const char *want)
{
    const char *p;

    for (p = line; *p != '\0' && *p != '='; p++) {
        int c = (unsigned char)*p;

        if (es_cx_blank(c) || c == '_' || c == '-') {
            continue;
        }
        if (*want == '\0' || es_cx_lower(c) != *want) {
            return 0;
        }
        want++;
    }
    if (*p != '=' || *want != '\0') {
        return 0;
    }
    p++;
    while (es_cx_blank((unsigned char)*p)) {
        p++;
    }
    return p;
}

/* Is the rest of the line this word (lower case) and nothing else? */
static int es_cx_word(const char *p, const char *word)
{
    while (*word != '\0' && es_cx_lower((unsigned char)*p) == *word) {
        p++;
        word++;
    }
    while (es_cx_blank((unsigned char)*p)) {
        p++;
    }
    return *word == '\0' && *p == '\0';
}

int es_cx_popup_line(const char *line, int *popup)
{
    const char *p;

    if (line == 0 || popup == 0 || (p = es_cx_value(line, "cxpopup")) == 0) {
        return 0;
    }
    if (es_cx_word(p, "yes")) {
        *popup = 1;
    } else if (es_cx_word(p, "no")) {
        *popup = 0;
    } else {
        return -1;
    }
    return 1;
}

int es_cx_priority_line(const char *line, int *pri)
{
    const char *p;
    int neg = 0;
    int digits = 0;
    long v = 0;

    if (line == 0 || pri == 0 || (p = es_cx_value(line, "cxpriority")) == 0) {
        return 0;
    }
    if (*p == '+' || *p == '-') {
        neg = *p == '-';
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        if (v > 1000) {
            return -1;
        }
        digits++;
        p++;
    }
    while (es_cx_blank((unsigned char)*p)) {
        p++;
    }
    if (digits == 0 || *p != '\0') {
        return -1;
    }
    if (neg) {
        v = -v;
    }
    if (v < ES_CX_PRI_MIN || v > ES_CX_PRI_MAX) {
        return -1;
    }
    *pri = (int)v;
    return 1;
}
