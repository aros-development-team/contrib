/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * panels.c - dock/panel edge-reservation policy.
 */

#include "panels.h"

/* Which edge does this box reserve? The thin dimension picks the
 * orientation; the nearer edge wins if the box sits in its outer band. */
int es_panel_classify(const ESRect *scr, const ESRect *b)
{
    int horizontal = (b->w >= b->h);

    if (horizontal) {
        int gap_top = b->y - scr->y;
        int gap_bottom = (scr->y + scr->h) - (b->y + b->h);
        int band = scr->h / ES_PANEL_MAX_GAP_DIV;

        if (b->h > scr->h / ES_PANEL_MAX_THICK_DIV) {
            return ES_PEDGE_NONE;
        }
        if (b->w * 100 < scr->w * ES_PANEL_MIN_LEN_PCT) {
            return ES_PEDGE_NONE;
        }
        if (gap_top <= gap_bottom && gap_top <= band) {
            return ES_PEDGE_TOP;
        }
        if (gap_bottom < gap_top && gap_bottom <= band) {
            return ES_PEDGE_BOTTOM;
        }
        return ES_PEDGE_NONE;
    }
    {
        int gap_left = b->x - scr->x;
        int gap_right = (scr->x + scr->w) - (b->x + b->w);
        int band = scr->w / ES_PANEL_MAX_GAP_DIV;

        if (b->w > scr->w / ES_PANEL_MAX_THICK_DIV) {
            return ES_PEDGE_NONE;
        }
        /* standing: its shape is enough, see panels.h */
        if (b->h * 100 < scr->h * ES_PANEL_MIN_LEN_PCT &&
            b->h < b->w * ES_PANEL_MIN_ASPECT) {
            return ES_PEDGE_NONE;
        }
        if (gap_left <= gap_right && gap_left <= band) {
            return ES_PEDGE_LEFT;
        }
        if (gap_right < gap_left && gap_right <= band) {
            return ES_PEDGE_RIGHT;
        }
        return ES_PEDGE_NONE;
    }
}

const char *es_panel_edge_name(int edge)
{
    switch (edge) {
    case ES_PEDGE_LEFT:
        return "dock:left";
    case ES_PEDGE_RIGHT:
        return "dock:right";
    case ES_PEDGE_TOP:
        return "dock:top";
    case ES_PEDGE_BOTTOM:
        return "dock:bottom";
    default:
        return "no-reserve";
    }
}

static int es_max(int a, int b)
{
    return a > b ? a : b;
}

void es_panel_begin(ESInsets *out)
{
    out->l = out->t = out->r = out->b = 0;
}

int es_panel_depth(const ESRect *scr, const ESRect *b)
{
    switch (es_panel_classify(scr, b)) {
    case ES_PEDGE_LEFT:
        return (b->x + b->w) - scr->x;
    case ES_PEDGE_RIGHT:
        return (scr->x + scr->w) - b->x;
    case ES_PEDGE_TOP:
        return (b->y + b->h) - scr->y;
    case ES_PEDGE_BOTTOM:
        return (scr->y + scr->h) - b->y;
    default:
        return 0;
    }
}

void es_panel_add(const ESRect *scr, const ESRect *b, ESInsets *out)
{
    int depth = es_panel_depth(scr, b);

    switch (es_panel_classify(scr, b)) {
    case ES_PEDGE_LEFT:
        out->l = es_max(out->l, depth);
        break;
    case ES_PEDGE_RIGHT:
        out->r = es_max(out->r, depth);
        break;
    case ES_PEDGE_TOP:
        out->t = es_max(out->t, depth);
        break;
    case ES_PEDGE_BOTTOM:
        out->b = es_max(out->b, depth);
        break;
    default:
        break;
    }
}

void es_panel_end(ESInsets *out, int margin_px)
{
    /* breathing room: snapped windows never sit glued to a panel */
    if (out->l > 0) {
        out->l += margin_px;
    }
    if (out->r > 0) {
        out->r += margin_px;
    }
    if (out->t > 0) {
        out->t += margin_px;
    }
    if (out->b > 0) {
        out->b += margin_px;
    }
}

void es_panel_insets(const ESRect *scr, const ESRect *boxes, int count,
                     int margin_px, ESInsets *out)
{
    int i;

    es_panel_begin(out);
    for (i = 0; i < count; i++) {
        es_panel_add(scr, &boxes[i], out);
    }
    es_panel_end(out, margin_px);
}

/* The notification servers by the name of their task, exactly. */
static const char *const es_notifiers[] = {
    "MagicBeacon",      /* MorphOS */
    "RinghioServer",    /* AmigaOS 4: SYS:System/RinghioServer, started
                         * by Workbench (task name seen on 4.1 FE U3) */
    0
};

int es_panel_owner_is_notifier(const char *task_name)
{
    int i;

    if (task_name == 0) {
        return 0;
    }
    for (i = 0; es_notifiers[i] != 0; i++) {
        const char *a = task_name;
        const char *b = es_notifiers[i];

        while (*a != '\0' && *a == *b) {
            a++;
            b++;
        }
        if (*a == '\0' && *b == '\0') {
            return 1;
        }
    }
    return 0;
}
