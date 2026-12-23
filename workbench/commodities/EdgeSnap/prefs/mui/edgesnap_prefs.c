/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * EdgeSnap preferences for MorphOS and AROS - a MUI window. On MorphOS
 * it is a program of its own; on AROS (ES_PREFS_BUILTIN) it is part of
 * the commodity, which runs it in a second process: see prefs_window.h.
 *
 * The twin of prefs/os4/edgesnap_prefs.c, and deliberately so: both
 * walk es_settings(), the table in core/config.c that describes the
 * vocabulary, and turn each entry into the widget its kind calls for -
 * here a slider for a number, a checkmark for a flag, a cycle for a
 * choice, a row of checkmarks for the zone mask. Adding a setting to
 * the table puts it in both windows without either being touched.
 *
 * Save writes ENVARC: and ENV:, Use writes ENV: only, Cancel writes
 * nothing - the three buttons every Amiga preferences program has. The
 * running EdgeSnap watches ENV: and reconfigures itself, so there is
 * no protocol between this program and the commodity at all.
 *
 * One row is not EdgeSnap's: "Windows can move off-screen" is the
 * system's own setting, the one IControl offers, kept in IControl's
 * file (prefs/offscreen_sys.c). It is here because a drag only snaps
 * where the pointer can reach the edge, and with that setting off a
 * dragged window stops at the edge and holds the pointer back. It sits
 * in a section named after the system, so that nobody takes it for one
 * of ours, and the system takes it up at once.
 *
 * From a Shell, and from the installer:
 *   EdgeSnapPrefs OFFSCREEN QUERY|ON|OFF
 * asks or sets that one thing without opening the window. QUERY
 * returns 0 for on and 5 for off; every form returns 10 when the
 * system's file is not one this program understands. On AROS the
 * command is EdgeSnap OFFSCREEN.
 */

#include <string.h>

#include <exec/types.h>
#include <libraries/mui.h>
#include <libraries/commodities.h>
#include <dos/dos.h>

#include <clib/alib_protos.h>   /* DoMethod                             */
#include <libraries/iffparse.h> /* MAKE_ID, for the window's saved id   */
#include <libraries/gadtools.h> /* struct NewMenu, for the Project menu */

#include <workbench/workbench.h>   /* struct DiskObject, the window's icon */

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/icon.h>

#include "config.h"
#include "prefs_io.h"
#include "offscreen_sys.h"
#include "support.h"
#include "es_locale.h"
#ifdef ES_PREFS_BUILTIN
#include <stdio.h>              /* snprintf */
#include <dos/dosextens.h>
#include <dos/dostags.h>        /* CreateNewProcTags */
#include <aros/asmcall.h>       /* AROS_PROCH */
#include "prefs_window.h"
#endif
#define ES_LOGO_WANT_PLANAR
#if defined(__MORPHOS__)
#define ES_LOGO_WANT_ARGB
#include <mui/Rawimage_mcc.h>
#elif defined(__AROS__)
#define ES_LOGO_WANT_ARGB
#endif
#ifdef ES_PREFS_BUILTIN
#include "es_logo_about.h"      /* the larger one, for About */
#else
#include "es_logo.h"
#endif
#include "edgesnap_version.h"
#include "edgesnap.h"

#ifdef ES_PREFS_BUILTIN
/* No $VER: here, the program's own is the commodity's. */
static const char es_version_cookie[] =
    "EdgeSnap " ES_VERSION " (" ES_VERSION_DATE ")";
#else
static const char es_version_cookie[] __attribute__((used)) =
    "$VER: EdgeSnapPrefs " ES_VERSION " (" ES_VERSION_DATE ") Michele Dipace";
#endif

#define ES_MAX_SETTINGS 48
#define ES_ZONE_COUNT   7
/* Six columns is three zones per row, a zone being a checkmark and its
 * label. The labels are short ("Top left", "Bottom right"), so three
 * sit comfortably and the block is two rows deep instead of one very
 * wide one. */
#define ES_ZONE_COLS    6

/* The zones in the order a person reads them, not the order the bits
 * happen to sit in. Kept identical to the AmigaOS 4 window. */
static const int es_zone_order[ES_ZONE_COUNT] = {
    ES_ZONE_LEFT, ES_ZONE_RIGHT,
    ES_ZONE_TOP_LEFT, ES_ZONE_TOP_RIGHT,
    ES_ZONE_BOTTOM_LEFT, ES_ZONE_BOTTOM_RIGHT,
    ES_ZONE_MAX
};

static const char *const es_zone_label[ES_ZONE_COUNT] = {
    ES_N("Left"), ES_N("Right"), ES_N("Top left"), ES_N("Top right"),
    ES_N("Bottom left"), ES_N("Bottom right"), ES_N("Maximize")
};

enum {
    ES_ID_SAVE = 1,
    ES_ID_USE,
    ES_ID_CANCEL,
    ES_ID_SHOW,
    ES_ID_ABOUT,
    ES_ID_NOTE_DONE
};

/* The Project menu. MUI hands an item's user data back from
 * MUIM_Application_NewInput as if a button had returned it. */
static const struct NewMenu es_menu[] = {
    { NM_TITLE, (STRPTR)ES_N("Project"),                 NULL, 0, 0, NULL },
    { NM_ITEM,  (STRPTR)ES_N("About..."),                (STRPTR)"?", 0, 0,
                (APTR)ES_ID_ABOUT },
    { NM_ITEM,  NM_BARLABEL,                       NULL, 0, 0, NULL },
#ifdef ES_PREFS_BUILTIN
    /* as in AROS's own commodities: Hide closes the window, Quit stops
     * the program */
    { NM_ITEM,  (STRPTR)ES_N("Hide"),                    (STRPTR)"H", 0, 0,
                (APTR)ES_ID_CANCEL },
#endif
    { NM_ITEM,  (STRPTR)ES_N("Quit"),                    (STRPTR)"Q", 0, 0,
                (APTR)MUIV_Application_ReturnID_Quit },
    { NM_END,   NULL,                              NULL, 0, 0, NULL }
};
#define ES_MENU_LINES (sizeof(es_menu) / sizeof(es_menu[0]))

struct ESPrefsGui {
    ESConfig cfg;
    ESHotkeys keys;
    Object *pages;
    char *page_name[ES_MAX_SETTINGS + 1];
    int hotkey_page;
    Object *app;
    Object *win;
    Object *offscreen;      /* the system's setting, not ours        */
    int off_was;            /* as the window found it: 1, 0, or -1   */
                            /* for a file this program cannot read   */
    Object *field[ES_MAX_SETTINGS];
    Object *zone[ES_ZONE_COUNT];
    /* MUI keeps the pointer we hand it, it does not copy the text, so
     * the labels have to outlive the call that builds them. The table's
     * own labels have no colon: they also feed the AmigaGuide manual,
     * where "Edge distance: - Distance from..." would read badly. The
     * style guide wants one here, so the window adds it. */
    char label[ES_MAX_SETTINGS][64];
    int scroll;             /* a short screen: the pages scroll      */
    struct NewMenu menu[ES_MENU_LINES];     /* in the user's language */
    struct DiskObject *icon;
#ifdef ES_PREFS_BUILTIN
    Object *note;           /* the open message window, or NULL      */
    char note_text[512];
#endif
};

struct Library *MUIMasterBase;
#ifndef ES_PREFS_BUILTIN
/* MorphOS's startup opens Intuition for us. In the commodity both bases
 * are its own. */
struct Library *CxBase;
#endif

/* ------------------------------------------------------ the widgets */

/*
 * A cycle gadget wants a plain char ** it can keep; the table hands
 * out const char *const *. Copying the pointers into a small array of
 * the right type is honest and costs nothing - the strings themselves
 * are literals that outlive the window.
 */
static char *es_cycle_entries[8];

static char **es_choices(const char *const *choices)
{
    int n = 0;

    while (choices[n] != 0 && n < 7) {
        es_cycle_entries[n] = (char *)es_tr(choices[n]);
        n++;
    }
    es_cycle_entries[n] = 0;
    return es_cycle_entries;
}

static Object *es_widget(struct ESPrefsGui *gui, const ESSetting *s,
                         int index)
{
    int value = es_setting_value(&gui->cfg, index);

    switch (s->kind) {
    case ES_SET_BOOL:
        {
            Object *o = MUI_MakeObject(MUIO_Checkmark, NULL);

            if (o != NULL) {
                set(o, MUIA_Selected, value ? TRUE : FALSE);
                set(o, MUIA_CycleChain, 1);
            }
            return o;
        }
    case ES_SET_CHOICE:
        {
            Object *o = MUI_MakeObject(MUIO_Cycle, NULL,
                                       es_choices(s->choices));

            if (o != NULL) {
                set(o, MUIA_Cycle_Active, value);
                set(o, MUIA_CycleChain, 1);
            }
            return o;
        }
    case ES_SET_KEY:
        return StringObject,
            StringFrame,
            MUIA_String_Contents, (ESTagData)es_setting_text(&gui->keys, index),
            MUIA_String_MaxLen, ES_HOTKEY_SIZE,
            MUIA_CycleChain, 1,
        End;
    case ES_SET_ZONES:
        return NULL;    /* built by es_zone_group() */
    default:
        return SliderObject,
            MUIA_Numeric_Min, s->min,
            MUIA_Numeric_Max, s->max,
            MUIA_Numeric_Value, value,
            MUIA_CycleChain, 1,
        End;
    }
}

/* The zone mask gets a row of checkmarks rather than a cryptic number. */
static Object *es_zone_group(struct ESPrefsGui *gui)
{
    struct TagItem tags[5 + ES_ZONE_COUNT * 2 + ES_ZONE_COLS + 1];
    int n = 0;
    int cells = 0;
    int i;

    /*
     * A grid, not one long row. As a single horizontal group the seven
     * zones set a minimum width the window could never go below, which
     * is what stopped it from being resized (reported by a MorphOS user
     * against 0.1). Each pair is checkmark then label, so the label
     * sits on the right where the style guide wants it.
     */
    tags[n].ti_Tag = MUIA_Group_Columns;
    tags[n++].ti_Data = ES_ZONE_COLS;
    /*
     * No horizontal weight: a column group hands extra width to the
     * columns that hold something elastic, and the padding rectangles
     * sit in the last four columns only - so "Top left" and "Bottom
     * right" followed the window's right edge while the others stayed
     * put (seen on MorphOS). At weight zero the grid keeps its natural
     * width, and the empty space placed AFTER it below takes the slack.
     */
    tags[n].ti_Tag = MUIA_HorizWeight;
    tags[n++].ti_Data = 0;
    /* Packed left is right; packed TIGHT is not. Room between the
     * columns, so a box and the next label are not one lump. */
    tags[n].ti_Tag = MUIA_Group_HorizSpacing;
    tags[n++].ti_Data = 16;
    tags[n].ti_Tag = MUIA_Group_VertSpacing;
    tags[n++].ti_Data = 4;
    for (i = 0; i < ES_ZONE_COUNT; i++) {
        int zone = es_zone_order[i];
        int on = (gui->cfg.engine.zones_mask & ES_ZONEBIT(zone)) != 0;
        Object *check = MUI_MakeObject(MUIO_Checkmark, NULL);
        Object *label = LLabel((char *)es_tr(es_zone_label[i]));

        gui->zone[i] = check;
        if (check == NULL) {
            continue;
        }
        set(check, MUIA_Selected, on ? TRUE : FALSE);
        set(check, MUIA_CycleChain, 1);
        tags[n].ti_Tag = MUIA_Group_Child;
        tags[n++].ti_Data = (ESTagData)check;
        cells++;
        if (label != NULL) {
            tags[n].ti_Tag = MUIA_Group_Child;
            tags[n++].ti_Data = (ESTagData)label;
            cells++;
        }
    }
    /*
     * A column group wants whole rows: seven zones are fourteen cells,
     * which does not divide by six. Fill the remainder with empty space
     * rather than leaving MUI to make sense of half a row.
     */
    while ((cells % ES_ZONE_COLS) != 0) {
        Object *gap = MUI_NewObject(MUIC_Rectangle, TAG_DONE);

        if (gap == NULL) {
            break;
        }
        tags[n].ti_Tag = MUIA_Group_Child;
        tags[n++].ti_Data = (ESTagData)gap;
        cells++;
    }
    tags[n].ti_Tag = TAG_DONE;
    tags[n].ti_Data = 0;
    {
        Object *grid = MUI_NewObjectA(MUIC_Group, tags);
        Object *slack = MUI_NewObject(MUIC_Rectangle, TAG_DONE);

        if (grid == NULL || slack == NULL) {
            return grid;
        }
        return MUI_NewObject(MUIC_Group,
                             MUIA_Group_Horiz, TRUE,
                             MUIA_Group_Child, (ESTagData)grid,
                             MUIA_Group_Child, (ESTagData)slack,
                             TAG_DONE);
    }
}

/*
 * The settings group. Two columns - label, widget - and the children
 * are handed to MUI_NewObjectA as a tag array because how many there
 * are is the table's business, not this file's.
 */
/* The table's label with a colon, in storage that lives as long as the
 * window does. */
static const char *es_label(struct ESPrefsGui *gui, int index,
                            const char *text)
{
    char *out = gui->label[index];
    int n = 0;

    while (text[n] != '\0' && n < 62) {
        out[n] = text[n];
        n++;
    }
    out[n++] = ':';
    out[n] = '\0';
    return out;
}

/* Same group as the previous row? The table keeps a section's settings
 * together, so a change of string is a change of section. */
static int es_same_group(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/*
 * A checkmark left aligned in its column. On its own MUI centres it in
 * the cell, so it floats away from the sliders underneath; followed by
 * empty space it sits at the left edge of the widget column, in line
 * with them.
 */
static Object *es_left_aligned(Object *o)
{
    Object *gap = MUI_NewObject(MUIC_Rectangle, TAG_DONE);

    if (o == NULL || gap == NULL) {
        return o;
    }
    return MUI_NewObject(MUIC_Group,
                         MUIA_Group_Horiz, TRUE,
                         MUIA_Group_Child, (ESTagData)o,
                         MUIA_Group_Child, (ESTagData)gap,
                         TAG_DONE);
}

/* One framed section, rows [first..last] of the table. */
static Object *es_section(struct ESPrefsGui *gui, const ESSetting *t,
                          int first, int last)
{
    struct TagItem tags[4 + ES_MAX_SETTINGS * 2 + 1];
    int n = 0;
    int i;

    /*
     * No MUIA_FrameTitle. The frame draws its title where it likes,
     * through the top line, and nothing moves it up: on MorphOS the
     * words sat on the line in some sections and beside it in others,
     * and a group background did not settle it. So the title is a bold
     * text ABOVE the framed group (see the wrapper below), which cannot
     * be on the line by construction and reads the same in every
     * section.
     */
    tags[n].ti_Tag = MUIA_Frame;
    tags[n++].ti_Data = MUIV_Frame_Group;
    tags[n].ti_Tag = MUIA_Background;
    tags[n++].ti_Data = MUII_GroupBack;
    tags[n].ti_Tag = MUIA_Group_Columns;
    tags[n++].ti_Data = 2;

    for (i = first; i <= last; i++) {
        Object *widget;
        Object *label;

        if (t[i].kind == ES_SET_ZONES) {
            widget = es_zone_group(gui);
        } else {
            widget = es_widget(gui, &t[i], i);
        }
        gui->field[i] = widget;
        if (widget != NULL) {
            set(widget, MUIA_ShortHelp, (ESTagData)es_tr(t[i].help));
        }
        if (widget == NULL) {
            continue;
        }
        /*
         * Inside a section every row reads "label: widget", so a
         * checkmark keeps that shape too: its label on the right would
         * break the column the sliders line up in. The zone GRID is the
         * exception and keeps its labels beside the boxes, because
         * there the pairs ARE the layout.
         */
        if (t[i].kind == ES_SET_BOOL) {
            widget = es_left_aligned(widget);
        }
        label = (t[i].kind == ES_SET_BOOL)
            ? Label1((char *)es_label(gui, i, es_tr(t[i].label)))
            : Label2((char *)es_label(gui, i, es_tr(t[i].label)));
        if (label != NULL) {
            tags[n].ti_Tag = MUIA_Group_Child;
            tags[n++].ti_Data = (ESTagData)label;
        }
        tags[n].ti_Tag = MUIA_Group_Child;
        tags[n++].ti_Data = (ESTagData)widget;
    }
    tags[n].ti_Tag = TAG_DONE;
    tags[n].ti_Data = 0;
    {
        Object *body = MUI_NewObjectA(MUIC_Group, tags);
        Object *title = MUI_NewObject(MUIC_Text,
                                      MUIA_Text_Contents, (ESTagData)es_tr(t[first].group),
                                      MUIA_Text_PreParse, (ESTagData)"\33b",
                                      TAG_DONE);

        if (body == NULL || title == NULL) {
            return body;
        }
        return MUI_NewObject(MUIC_Group,
                             MUIA_Group_Child, (ESTagData)title,
                             MUIA_Group_Child, (ESTagData)body,
                             TAG_DONE);
    }
}

/*
 * The window is one framed section per group, in table order. Four
 * margins under a "Margins" title read better than four labels each
 * repeating the word, which is what a MorphOS user pointed out about
 * 0.1, and the sections come from the shared table so the AmigaOS 4
 * window and the manual show the same ones.
 */
static Object *es_settings_group(struct ESPrefsGui *gui,
                                  const ESSetting *t, int first, int last)
{
    struct TagItem tags[ES_MAX_SETTINGS + 2];
    int n = 0;
    int i;

    for (i = first + 1; i <= last + 1; i++) {
        Object *sect;

        if (i <= last && es_same_group(t[i].group, t[first].group)) {
            continue;
        }
        sect = es_section(gui, t, first, i - 1);
        if (sect != NULL) {
            tags[n].ti_Tag = MUIA_Group_Child;
            tags[n++].ti_Data = (ESTagData)sect;
        }
        first = i;
    }
    tags[n].ti_Tag = TAG_DONE;
    tags[n].ti_Data = 0;
    return MUI_NewObjectA(MUIC_Group, tags);
}

/*
 * The system's own setting, in a section of its own named after the
 * system. A file this program cannot read leaves the box greyed out
 * rather than guessing what the system would make of a rewritten one.
 */
static Object *es_offscreen_group(struct ESPrefsGui *gui)
{
    static char label[64];
    /* As bubble help, not as text in the window: two more lines made
     * the window 735 pixels tall, on AROS One's 768. */
    const char *help =
        ES_T("The system's own setting, the same one IControl has.\n"
             "Without it a dragged window stops at the edge of the screen,\n"
             "and holds the pointer back with it.");
    Object *check = MUI_MakeObject(MUIO_Checkmark, NULL);
    Object *body;
    Object *title;

    {
        const char *text = ES_T("Windows can move off-screen");
        int n = 0;

        while (text[n] != '\0' && n < 62) {
            label[n] = text[n];
            n++;
        }
        label[n++] = ':';
        label[n] = '\0';
    }
    gui->offscreen = check;
    if (check == NULL) {
        return MUI_NewObject(MUIC_Rectangle, TAG_DONE);
    }
    set(check, MUIA_Selected, gui->off_was == 1 ? TRUE : FALSE);
    set(check, MUIA_CycleChain, 1);
    set(check, MUIA_ShortHelp, (ESTagData)help);
    if (gui->off_was < 0) {
        set(check, MUIA_Disabled, TRUE);
    }
    body = MUI_NewObject(MUIC_Group,
                         MUIA_Frame, MUIV_Frame_Group,
                         MUIA_Background, MUII_GroupBack,
                         MUIA_Group_Columns, 2,
                         MUIA_Group_Child, (ESTagData)Label1(label),
                         MUIA_Group_Child, (ESTagData)es_left_aligned(check),
                         TAG_DONE);
    title = MUI_NewObject(MUIC_Text,
                          MUIA_Text_Contents, (ESTagData)eso_system(),
                          MUIA_Text_PreParse, (ESTagData)"\33b",
                          TAG_DONE);
    if (body == NULL || title == NULL) {
        return body != NULL ? body : MUI_NewObject(MUIC_Rectangle, TAG_DONE);
    }
    return MUI_NewObject(MUIC_Group,
                         MUIA_Group_Child, (ESTagData)title,
                         MUIA_Group_Child, (ESTagData)body,
                         TAG_DONE);
}

/* Both page titles and their sections come from the settings table.
 * The system's off-screen setting follows the Screen page's last group.
 * Docks and margins have that page to themselves since 0.54: with them
 * on the Snapping page the window was taller than a 768-line screen
 * with a larger font, and Save, Use and Cancel fell off the bottom
 * (a Pi-Top at 1366x768, 2026-11-13). */
/*
 * A screen too short for the window as it is. The tallest page makes
 * the window 547 to 630 pixels tall, by system and theme, and a screen
 * of 640x480, 800x600 or a PAL 576 lines cannot hold that: Save, Use
 * and Cancel went off the bottom. On such a screen every page scrolls
 * instead, and the window can be as short as the screen; anywhere else
 * the window stays as it was, with no scroll bar in sight.
 */
#ifndef ES_SHORT_SCREEN
#define ES_SHORT_SCREEN 720
#endif

static int es_short_screen(void)
{
    struct Screen *scr = LockPubScreen(NULL);
    int h;

    if (scr == NULL) {
        return 0;
    }
    h = scr->Height;
    UnlockPubScreen(NULL, scr);
    return h < ES_SHORT_SCREEN;
}

/* The page in a group that scrolls up and down, or NULL. A group that
 * cannot be made disposes of the children it was given, so on NULL the
 * page is gone either way. */
static Object *es_scrolling(Object *page)
{
    Object *virt;

    virt = MUI_NewObject(MUIC_Virtgroup,
                         MUIA_Group_Child, (ESTagData)page,
                         TAG_DONE);
    if (virt == NULL) {
        return NULL;
    }
    return MUI_NewObject(MUIC_Scrollgroup,
                         MUIA_Scrollgroup_FreeHoriz, FALSE,
                         MUIA_Scrollgroup_Contents, (ESTagData)virt,
                         TAG_DONE);
}

static Object *es_settings_pages(struct ESPrefsGui *gui)
{
    struct TagItem tags[ES_MAX_SETTINGS + 2];
    const ESSetting *t;
    int count, first = 0, pages = 0, n = 0, i;

    t = es_settings(&count);
    if (count > ES_MAX_SETTINGS) {
        return NULL;
    }
    tags[n].ti_Tag = MUIA_Register_Titles;
    tags[n++].ti_Data = (ESTagData)gui->page_name;
    for (i = 1; i <= count; i++) {
        Object *body;
        int screen;

        if (i < count && es_same_group(t[i].page, t[first].page)) {
            continue;
        }
        screen = es_same_group(t[first].page, "Screen");
        body = es_settings_group(gui, t, first, i - 1);
        /*
         * Every page ends in empty space that takes what is left over:
         * the pages share the height of the tallest, and a shorter one
         * without it was centred, with a gap above its first section
         * (seen on MorphOS, 2026-10-20). The Screen page also carries
         * the system's own setting, after its last group.
         */
        if (body != NULL) {
            body = MUI_NewObject(MUIC_Group,
                                 MUIA_Group_Child, (ESTagData)body,
                                 screen ? MUIA_Group_Child : TAG_IGNORE,
                                     screen ?
                                     (ESTagData)es_offscreen_group(gui) : 0,
                                 MUIA_Group_Child,
                                     (ESTagData)MUI_NewObject(MUIC_Rectangle,
                                                              TAG_DONE),
                                 TAG_DONE);
        }
        if (body != NULL && gui->scroll) {
            body = es_scrolling(body);
        }
        if (body == NULL) {
            /* the pages built so far belong to no Register yet */
            while (--n > 0) {
                MUI_DisposeObject((Object *)tags[n].ti_Data);
            }
            return NULL;
        }
        gui->page_name[pages] = (char *)es_tr(t[first].page);
        if (es_same_group(t[first].page, "Hotkeys")) {
            gui->hotkey_page = pages;
        }
        pages++;
        tags[n].ti_Tag = MUIA_Group_Child;
        tags[n++].ti_Data = (ESTagData)body;
        first = i;
    }
    gui->page_name[pages] = NULL;
    tags[n].ti_Tag = TAG_DONE;
    tags[n].ti_Data = 0;
    gui->pages = MUI_NewObjectA(MUIC_Register, tags);
    return gui->pages;
}

/*
 * The logo, built into the program: nothing to install and nothing to
 * find at run time. As a part of the commodity it stands in About, as on
 * AmigaOS 3; a program of its own, whose About is a requester and takes
 * text only, has it bottom left beside the buttons. On MorphOS the
 * system's Rawimage.mcc draws it in full colour with its alpha, from the
 * same ARGB pixels AmigaOS 4 uses, and on AROS Zune's Pixmap.mui does;
 * the Bodychunk, colour 0 transparent and fifteen greys, has hard
 * stair-stepped edges. A system without either class gets the
 * Bodychunk, which MUI and Zune draw and remap on a screen with few
 * colours. NULL is fine: the window goes without.
 */
#if defined(__MORPHOS__)
/* struct MUI_RawimageData is four ULONGs and then the pixels; the class
 * reads them while the window is open, so the block lives as long as
 * the program. */
static ULONG es_logo_raw[4 + ES_LOGO_W * ES_LOGO_H];
#elif defined(__AROS__)
#ifndef MUIC_Pixmap
#define MUIC_Pixmap "Pixmap.mui"
#endif
#ifndef MUIA_Pixmap_Data
#define MUIA_Pixmap_Data   (MUIB_MUI | 0x00429ea0)
#define MUIA_Pixmap_Format (MUIB_MUI | 0x0042ab14)
#define MUIA_Pixmap_Width  (MUIB_MUI | 0x0042ccb8)
#define MUIA_Pixmap_Height (MUIB_MUI | 0x004288be)
#endif
#ifndef MUIV_Pixmap_Format_ARGB32
#define MUIV_Pixmap_Format_ARGB32 2
#endif
/* Pixmap.mui takes ARGB32 as the bytes alpha, red, green, blue, whatever
 * the processor's byte order; it draws from them, not from a copy, so
 * they live as long as the program. */
static UBYTE es_logo_raw[ES_LOGO_W * ES_LOGO_H * 4];
#endif

static Object *es_logo_object(void)
{
#ifdef __MORPHOS__
    struct MUI_RawimageData *ri = (struct MUI_RawimageData *)es_logo_raw;
    Object *raw;

    ri->ri_Width = ES_LOGO_W;
    ri->ri_Height = ES_LOGO_H;
    ri->ri_Format = RAWIMAGE_FORMAT_RAW_ARGB_ID;
    ri->ri_Size = sizeof(es_logo_argb);
    memcpy(ri->ri_Data, es_logo_argb, sizeof(es_logo_argb));
    raw = MUI_NewObject(MUIC_Rawimage,
                        MUIA_Rawimage_Data, (ESTagData)ri,
                        MUIA_FixWidth, ES_LOGO_W,
                        MUIA_FixHeight, ES_LOGO_H,
                        TAG_DONE);
    if (raw != NULL)
        return raw;
#elif defined(__AROS__)
    Object *raw;
    ULONG i;

    for (i = 0; i < ES_LOGO_W * ES_LOGO_H; i++) {
        es_logo_raw[i * 4 + 0] = (UBYTE)(es_logo_argb[i] >> 24);
        es_logo_raw[i * 4 + 1] = (UBYTE)(es_logo_argb[i] >> 16);
        es_logo_raw[i * 4 + 2] = (UBYTE)(es_logo_argb[i] >> 8);
        es_logo_raw[i * 4 + 3] = (UBYTE)es_logo_argb[i];
    }
    raw = MUI_NewObject(MUIC_Pixmap,
                        MUIA_Pixmap_Width, ES_LOGO_W,
                        MUIA_Pixmap_Height, ES_LOGO_H,
                        MUIA_Pixmap_Format, MUIV_Pixmap_Format_ARGB32,
                        MUIA_Pixmap_Data, (ESTagData)es_logo_raw,
                        MUIA_FixWidth, ES_LOGO_W,
                        MUIA_FixHeight, ES_LOGO_H,
                        TAG_DONE);
    if (raw != NULL)
        return raw;
#endif
    return MUI_NewObject(MUIC_Bodychunk,
                         MUIA_Bodychunk_Body, (ESTagData)es_logo_body,
                         MUIA_Bodychunk_Compression, 0,
                         MUIA_Bodychunk_Depth, ES_LOGO_DEPTH,
                         MUIA_Bodychunk_Masking, 0,
                         MUIA_Bitmap_Width, ES_LOGO_W,
                         MUIA_Bitmap_Height, ES_LOGO_H,
                         MUIA_Bitmap_SourceColors, (ESTagData)es_logo_colors,
                         MUIA_Bitmap_Transparent, 0,
                         MUIA_FixWidth, ES_LOGO_W,
                         MUIA_FixHeight, ES_LOGO_H,
                         TAG_DONE);
}

/* ---------------------------------------------------- the messages */

static void es_chosen(struct ESPrefsGui *gui, int id);

static const int es_ids_ok[] = { ES_ID_NOTE_DONE };

/*
 * A message with its buttons, written as for MUI_RequestA. ids[n] is
 * what button n means, counted as MUI_RequestA counts them: the first
 * is 1, the last is 0. es_chosen() hears of it.
 *
 * MUI_RequestA waits for the answer. A program of its own can afford
 * that; as a part of the commodity it would keep Exchange from removing
 * it, and the installer from replacing it, for as long as the message
 * stood there. So there it is one more window of the application, and
 * the button comes back through the event loop like any other.
 */
#ifdef ES_PREFS_BUILTIN
static void es_note_close(struct ESPrefsGui *gui)
{
    if (gui->note == NULL) {
        return;
    }
    set(gui->note, MUIA_Window_Open, FALSE);
    DoMethod(gui->app, OM_REMMEMBER, (ESTagData)gui->note);
    MUI_DisposeObject(gui->note);
    gui->note = NULL;
    set(gui->win, MUIA_Window_Sleep, FALSE);
    set(gui->win, MUIA_Window_Activate, TRUE);
}

/* The message window; a logo, if there is one, goes left of the text. */
static void es_note(struct ESPrefsGui *gui, Object *logo, const char *title,
                    const char *buttons, const int *ids, const char *body,
                    const char *const *args)
{
    char label[128];
    Object *text;
    Object *row;
    Object *button = NULL;
    size_t at = 0;
    int n = 1;

    es_note_close(gui);
    if (args != NULL) {
        snprintf(gui->note_text, sizeof(gui->note_text), body,
                 args[0], args[1], args[2]);
        body = gui->note_text;
    }
    if (logo != NULL) {
        text = HGroup,
            MUIA_Group_HorizSpacing, 16,
            /* right: room for the longest title, the Italian one */
            MUIA_InnerLeft, 8, MUIA_InnerRight, 32,
            MUIA_InnerTop, 8, MUIA_InnerBottom, 8,
            Child, logo,
            Child, TextObject,
                MUIA_Text_Contents, (ESTagData)body,
            End,
        End;
    } else {
        text = TextObject,
            TextFrame,
            MUIA_Background, MUII_TextBack,
            MUIA_InnerLeft, 12, MUIA_InnerRight, 12,
            MUIA_InnerTop, 12, MUIA_InnerBottom, 12,
            MUIA_Text_Contents, (ESTagData)body,
        End;
    }
    gui->note = WindowObject,
        MUIA_Window_Title, (ESTagData)title,
        MUIA_Window_RefWindow, (ESTagData)gui->win,
        MUIA_Window_LeftEdge, MUIV_Window_LeftEdge_Centered,
        MUIA_Window_TopEdge, MUIV_Window_TopEdge_Centered,
        MUIA_Window_SizeGadget, FALSE,
        WindowContents, VGroup,
            Child, text,
            Child, row = HGroup,
                Child, HSpace(0),
            End,
        End,
    End;
    if (gui->note == NULL) {
        return;
    }
    for (;;) {
        char c = *buttons++;

        if (c != '|' && c != '\0') {
            if (at < sizeof(label) - 1) {
                label[at++] = c;
            }
            continue;
        }
        label[at] = '\0';
        at = 0;
        button = SimpleButton(label);
        if (button != NULL) {
            DoMethod(row, OM_ADDMEMBER, (ESTagData)button);
            DoMethod(row, OM_ADDMEMBER, (ESTagData)HSpace(0));
            set(button, MUIA_CycleChain, 1);
            DoMethod(button, MUIM_Notify, MUIA_Pressed, FALSE,
                     (ESTagData)gui->app, 2, MUIM_Application_ReturnID,
                     ids[c == '\0' ? 0 : n]);
        }
        if (c == '\0') {
            break;
        }
        n++;
    }
    DoMethod(gui->note, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
             (ESTagData)gui->app, 2, MUIM_Application_ReturnID, ids[0]);
    if (button != NULL) {
        set(gui->note, MUIA_Window_ActiveObject, (ESTagData)button);
    }
    DoMethod(gui->app, OM_ADDMEMBER, (ESTagData)gui->note);
    set(gui->win, MUIA_Window_Sleep, TRUE);
    set(gui->note, MUIA_Window_Open, TRUE);
    {
        ULONG open = 0;

        get(gui->note, MUIA_Window_Open, &open);
        if (!open) {
            es_note_close(gui);     /* never a sleeping window alone */
        }
    }
}

static void es_ask(struct ESPrefsGui *gui, const char *title,
                   const char *buttons, const int *ids, const char *body,
                   const char *const *args)
{
    es_note(gui, NULL, title, buttons, ids, body, args);
}
#else
static void es_ask(struct ESPrefsGui *gui, const char *title,
                   const char *buttons, const int *ids, const char *body,
                   const char *const *args)
{
    es_chosen(gui, ids[MUI_RequestA(gui->app, gui->win, 0, (char *)title,
                                    (char *)buttons, (char *)body,
                                    (APTR)args)]);
}
#endif

static void es_key_error(struct ESPrefsGui *gui, int bad, int duplicate,
                          const char *text)
{
    const ESSetting *t = es_settings(NULL);
    const char *args[3];
    const char *message;

    set(gui->pages, MUIA_Group_ActivePage, gui->hotkey_page);
    args[0] = es_tr(t[bad].label);
    args[1] = text;
    args[2] = NULL;
    if (duplicate >= 0) {
        args[2] = es_tr(t[duplicate].label);
        message = ES_T("The hotkey for %s:\n%s\n\nMatches %s. "
                       "Choose another key or leave it empty.");
    } else {
        message = ES_T("Invalid hotkey for %s:\n%s\n\nUse an input "
                       "description as Exchange writes it, or leave it "
                       "empty.");
    }
    es_ask(gui, ES_T("EdgeSnap Preferences"), ES_T("_OK"), es_ids_ok,
           message, args);
    set(gui->win, MUIA_Window_ActiveObject, (ESTagData)gui->field[bad]);
}

/* ------------------------------------------------------- the menu */

static void es_about(struct ESPrefsGui *gui)
{
#ifdef ES_PREFS_BUILTIN
    es_note(gui, es_logo_object(), ES_T("About EdgeSnap Preferences"),
            ES_T("_OK"), es_ids_ok, esp_about_body(), NULL);
#else
    es_ask(gui, ES_T("About EdgeSnap Preferences"), ES_T("_OK"), es_ids_ok,
           esp_about_body(), NULL);
#endif
}

/* A message's button. */
static void es_chosen(struct ESPrefsGui *gui, int id)
{
#ifdef ES_PREFS_BUILTIN
    es_note_close(gui);
#endif
    (void)id;
}

/* ------------------------------------------------ back to the file */

static int es_collect(struct ESPrefsGui *gui)
{
    const ESSetting *t;
    int count = 0;
    int i;

    t = es_settings(&count);
    if (count > ES_MAX_SETTINGS) {
        count = ES_MAX_SETTINGS;
    }
    for (i = 0; i < count; i++) {
        ULONG value = 0;

        if (gui->field[i] == NULL) {
            continue;
        }
        switch (t[i].kind) {
        case ES_SET_BOOL:
            get(gui->field[i], MUIA_Selected, &value);
            es_setting_apply(&gui->cfg, i, value ? 1 : 0);
            break;
        case ES_SET_CHOICE:
            get(gui->field[i], MUIA_Cycle_Active, &value);
            es_setting_apply(&gui->cfg, i, (int)value);
            break;
        case ES_SET_KEY:
            {
                STRPTR text = NULL;

                get(gui->field[i], MUIA_String_Contents, &text);
                if (text == NULL ||
                    es_setting_apply_text(&gui->keys, i, (const char *)text)
                        != ES_OK) {
                    es_key_error(gui, i, -1, text != NULL ?
                                  (const char *)text : "");
                    return 0;
                }
            }
            break;
        case ES_SET_ZONES:
            {
                unsigned mask = 0;
                int z;

                for (z = 0; z < ES_ZONE_COUNT; z++) {
                    ULONG on = 0;

                    if (gui->zone[z] == NULL) {
                        continue;
                    }
                    get(gui->zone[z], MUIA_Selected, &on);
                    if (on) {
                        mask |= ES_ZONEBIT(es_zone_order[z]);
                    }
                }
                es_setting_apply(&gui->cfg, i, (int)mask);
            }
            break;
        default:
            get(gui->field[i], MUIA_Numeric_Value, &value);
            /* Out of range is simply refused and the setting keeps
             * what it had: the slider's range and the parser's are the
             * same one, so this cannot normally happen. */
            es_setting_apply(&gui->cfg, i, (int)value);
            break;
        }
    }
    {
        int bad, duplicate;

        if (!esp_validate_hotkeys(&gui->keys, &bad, &duplicate)) {
            es_key_error(gui, bad, duplicate, es_setting_text(&gui->keys, bad));
            return 0;
        }
    }
    return 1;
}

/*
 * The window's id is what makes it remember its place and size. Zune
 * puts a remembered window back at that size even when its contents
 * have grown since: after an update from 0.4, in the same session, the
 * window opened without its Save, Use and Cancel buttons (AROS One 1.3,
 * 2026-10-03). So on AROS there is no id, and the window always opens
 * whole. MUI on MorphOS sizes a window to its contents, so there it
 * keeps its id.
 */
#ifdef __AROS__
#define ES_WINDOW_ID TAG_IGNORE, (ESTagData)0
#else
#define ES_WINDOW_ID MUIA_Window_ID, MAKE_ID('E', 'S', 'P', 'R')
#endif
/* On a short screen no id at all: a size remembered from a taller
 * screen won over the height asked for (MorphOS 3.21, 2026-11-28), and
 * the window has to fit the screen it opens on. */
#define ES_WINDOW_ID_IF(short_screen) \
    (short_screen) ? TAG_IGNORE : MUIA_Window_ID, \
    (short_screen) ? 0 : (ESTagData)MAKE_ID('E', 'S', 'P', 'R')

/*
 * The system's setting as the box shows it: Use for this session, Save
 * for the next start too, even when only an earlier Use had changed it.
 * The system takes it up at once, and a file that already says so is
 * not written at all. Returns 0 when the window has to stay, for the
 * message in it.
 */
static int es_store_offscreen(struct ESPrefsGui *gui, int permanent)
{
    ULONG on = 0;

    if (gui->offscreen == NULL || gui->off_was < 0) {
        return 1;
    }
    get(gui->offscreen, MUIA_Selected, &on);
    if (!eso_set(on ? 1 : 0, 1, permanent)) {
        es_ask(gui, ES_T("EdgeSnap Preferences"), ES_T("_OK"), es_ids_ok,
               ES_T("\33c\"Windows can move off-screen\" "
                    "could not be written:\nthe system's "
                    "preferences file refused it."), NULL);
#ifdef ES_PREFS_BUILTIN
        return 0;       /* the message is still to be read */
#endif
    }
    return 1;
}

/* ------------------------------------------------------------ icon */

struct Library *IconBase;

#ifdef ES_PREFS_BUILTIN
static char es_icon_path[512];
#endif

/*
 * The program's own icon, for MUI to show when the window is iconified
 * (without one MUI shows its own default). It is the icon beside the
 * program's file, under the name the program was started by: the
 * installers rename EdgeSnapPrefs to SYS:Prefs/EdgeSnap, so the name
 * is asked, not assumed. From a Shell the name is the command's; from
 * Workbench there is no Shell, and the task carries the file's name.
 */
static struct DiskObject *es_own_icon(void)
{
#ifdef ES_PREFS_BUILTIN
    /* found by the commodity, which knows its own name */
    if (IconBase == NULL || es_icon_path[0] == '\0') {
        return NULL;
    }
    return GetDiskObject((STRPTR)es_icon_path);
#else
    char name[256];
    char path[264];
    const char *base = NULL;
    struct Task *me = FindTask(NULL);

    if (IconBase == NULL) {
        return NULL;
    }
    if (GetProgramName((STRPTR)name, sizeof(name)) && name[0] != '\0') {
        base = (const char *)FilePart((STRPTR)name);
    } else if (me->tc_Node.ln_Name != NULL) {
        base = (const char *)FilePart((STRPTR)me->tc_Node.ln_Name);
    }
    if (base == NULL || base[0] == '\0' || strlen(base) > 200) {
        return NULL;
    }
    strcpy(path, "PROGDIR:");
    strcat(path, base);
    return GetDiskObject((STRPTR)path);
#endif
}

/* -------------------------------------------------- open and close */

/* Close the window and give back everything es_gui_open() took. */
static void es_gui_close(struct ESPrefsGui *gui)
{
    if (gui->app != NULL) {
        set(gui->win, MUIA_Window_Open, FALSE);
        MUI_DisposeObject(gui->app);     /* an open message goes with it */
        gui->app = NULL;
    }
    /* MUI does not free an icon it was given: the program does, after. */
    if (gui->icon != NULL) {
        FreeDiskObject(gui->icon);
        gui->icon = NULL;
    }
    if (IconBase != NULL) {
        CloseLibrary(IconBase);
        IconBase = NULL;
    }
    if (MUIMasterBase != NULL) {
        CloseLibrary(MUIMasterBase);
        MUIMasterBase = NULL;
    }
}

/*
 * Read the settings in effect and open the window on them. The catalog
 * is open by now, and stays open until the window is gone: MUI keeps
 * the pointers. Returns 0, with nothing left open, when it cannot.
 */
static int es_gui_open(struct ESPrefsGui *gui)
{
    Object *logo = NULL;
    Object *save;
    Object *use;
    Object *cancel;
    int i;

    memset(gui, 0, sizeof(*gui));
    gui->off_was = eso_query(0);
    if (gui->off_was >= 0 && eso_query(1) < 0) {
        gui->off_was = -1;     /* one of the two files is not ours to read */
    }
    esp_load(&gui->cfg, &gui->keys);

    MUIMasterBase = OpenLibrary(MUIMASTER_NAME, MUIMASTER_VMIN);
    if (MUIMasterBase == NULL) {
#ifndef ES_PREFS_BUILTIN
        Printf((CONST_STRPTR)"EdgeSnapPrefs: muimaster.library %ld is needed\n",
               (LONG)MUIMASTER_VMIN);
#endif
        return 0;
    }
    /* Optional: without it the window works and iconifies with MUI's
     * own icon. */
    IconBase = OpenLibrary("icon.library", 36);
    gui->icon = es_own_icon();
    /* Decided before the window is built: its height depends on it,
     * and the pages are built in the same call as the window. */
    gui->scroll = es_short_screen();

    memcpy(gui->menu, es_menu, sizeof(gui->menu));
    for (i = 0; gui->menu[i].nm_Type != NM_END; i++) {
        if (gui->menu[i].nm_Label != NM_BARLABEL) {
            gui->menu[i].nm_Label =
                (STRPTR)es_tr((const char *)gui->menu[i].nm_Label);
        }
    }
#ifndef ES_PREFS_BUILTIN
    logo = es_logo_object();
#endif
    save = SimpleButton(ES_T("_Save"));
    use = SimpleButton(ES_T("_Use"));
    cancel = SimpleButton(ES_T("_Cancel"));

    gui->app = ApplicationObject,
        MUIA_Application_Title,       "EdgeSnap",
        MUIA_Application_Version,     (ESTagData)es_version_cookie,
        MUIA_Application_Copyright,   "(c) 2026 Michele Dipace",
        MUIA_Application_Author,      "Michele Dipace",
        MUIA_Application_Description, (ESTagData)ES_T("Window snapping preferences"),
        MUIA_Application_Base,        "EDGESNAPPREFS",
        MUIA_Application_SingleTask,  TRUE,
#ifdef ES_PREFS_BUILTIN
        /* The commodity has a broker and an ARexx port already. */
        MUIA_Application_UseCommodities, FALSE,
        MUIA_Application_UseRexx,     FALSE,
#endif
        MUIA_Application_DiskObject,  (ESTagData)gui->icon,
        MUIA_Application_Menustrip,
            MUI_MakeObject(MUIO_MenustripNM, (ESTagData)gui->menu, 0),
        SubWindow, gui->win = WindowObject,
            MUIA_Window_Title, (ESTagData)ES_T("EdgeSnap Preferences"),
#ifdef __AROS__
            ES_WINDOW_ID,
#else
            ES_WINDOW_ID_IF(gui->scroll),
#endif
            /* scrolling pages ask for nothing: the window is made to
             * fit the screen instead */
            gui->scroll ? MUIA_Window_Height : TAG_IGNORE,
                (ESTagData)MUIV_Window_Height_Screen(90),
            WindowContents, VGroup,
                Child, es_settings_pages(gui),
                Child, HGroup,
                    /* without a logo the buttons take the whole row */
                    logo != NULL ? MUIA_Group_Child : TAG_IGNORE,
                        (ESTagData)logo,
                    Child, VGroup,
                        Child, VSpace(0),
                        Child, HGroup,
                            MUIA_Group_SameWidth, TRUE,
                            Child, save,
                            Child, use,
                            Child, cancel,
                        End,
                        Child, VSpace(0),
                    End,
                End,
            End,
        End,
    End;

    if (gui->app == NULL) {
#ifndef ES_PREFS_BUILTIN
        Printf((CONST_STRPTR)"EdgeSnapPrefs: the window would not build\n");
#endif
        es_gui_close(gui);
        return 0;
    }

    DoMethod(gui->app, MUIM_Notify, MUIA_Application_DoubleStart, MUIV_EveryTime,
             (ESTagData)gui->app, 2, MUIM_Application_ReturnID, ES_ID_SHOW);
    DoMethod(gui->win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
             (ESTagData)gui->app, 2, MUIM_Application_ReturnID, ES_ID_CANCEL);
    DoMethod(save, MUIM_Notify, MUIA_Pressed, FALSE,
             (ESTagData)gui->app, 2, MUIM_Application_ReturnID, ES_ID_SAVE);
    DoMethod(use, MUIM_Notify, MUIA_Pressed, FALSE,
             (ESTagData)gui->app, 2, MUIM_Application_ReturnID, ES_ID_USE);
    DoMethod(cancel, MUIM_Notify, MUIA_Pressed, FALSE,
             (ESTagData)gui->app, 2, MUIM_Application_ReturnID, ES_ID_CANCEL);

    set(gui->win, MUIA_Window_Open, TRUE);
    return 1;
}

/* What a button or a menu item asks for. */
enum { ES_GUI_STAY, ES_GUI_CLOSE, ES_GUI_QUIT };

static int es_gui_handle(struct ESPrefsGui *gui, ULONG id)
{
    if ((LONG)id == (LONG)MUIV_Application_ReturnID_Quit) {
        return ES_GUI_QUIT;
    }
    switch (id) {
    case ES_ID_SHOW:
        {
            struct Window *window = NULL;

#ifdef ES_PREFS_BUILTIN
            set(gui->app, MUIA_Application_Iconified, FALSE);
#endif
            set(gui->win, MUIA_Window_Open, TRUE);
            get(gui->win, MUIA_Window_Window, &window);
            if (window != NULL) {
                ScreenToFront(window->WScreen);
                WindowToFront(window);
                ActivateWindow(window);
            }
#ifdef ES_PREFS_BUILTIN
            /* A message still waits for its answer, and the window sleeps
             * until it has it: never leave it hidden behind the window. */
            window = NULL;
            if (gui->note != NULL) {
                get(gui->note, MUIA_Window_Window, &window);
            }
            if (window != NULL) {
                WindowToFront(window);
                ActivateWindow(window);
            }
#endif
        }
        break;
    case ES_ID_SAVE:
    case ES_ID_USE:
        if (es_collect(gui)) {
            int permanent = id == ES_ID_SAVE;

            if (esp_store(&gui->cfg, &gui->keys, permanent)) {
                return es_store_offscreen(gui, permanent) ? ES_GUI_CLOSE
                                                          : ES_GUI_STAY;
            }
            es_ask(gui, ES_T("EdgeSnap Preferences"), ES_T("_OK"), es_ids_ok,
                   ES_T("The preferences could not be written."), NULL);
        }
        break;
    case ES_ID_ABOUT:
        es_about(gui);
        break;
    case ES_ID_CANCEL:
        return ES_GUI_CLOSE;
    case ES_ID_NOTE_DONE:
        es_chosen(gui, (int)id);
        break;
    default:
        break;
    }
    return ES_GUI_STAY;
}

/* The window's life, from the first event to the last. */
static int es_gui_run(struct ESPrefsGui *gui)
{
    ULONG signals = 0;

    for (;;) {
        ULONG id = DoMethod(gui->app, MUIM_Application_NewInput, &signals);
        int what = es_gui_handle(gui, id);

        if (what != ES_GUI_STAY) {
            return what;
        }
        if (signals != 0) {
            signals = Wait(signals | SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_F);
            if ((signals & SIGBREAKF_CTRL_C) != 0) {
                /* a Ctrl-F that came with it stays for the next life */
                SetSignal(signals & SIGBREAKF_CTRL_F, SIGBREAKF_CTRL_F);
                return ES_GUI_CLOSE;
            }
            if ((signals & SIGBREAKF_CTRL_F) != 0) {
                es_gui_handle(gui, ES_ID_SHOW);
            }
        }
    }
}

#ifdef ES_PREFS_BUILTIN
/* ------------------------------------------- inside the commodity */

static struct ESPrefsGui es_gui;
static struct Task *es_commodity;
/* The window's process while there is one. It clears this itself, under
 * Forbid(), as the last thing it does. */
static struct Task * volatile es_gui_task;

AROS_PROCH(es_gui_process, argptr, argsize, SysBase)
{
    AROS_PROCFUNC_INIT

    int what;

    do {
        what = ES_GUI_CLOSE;
        if (es_gui_open(&es_gui)) {
            what = es_gui_run(&es_gui);
            es_gui_close(&es_gui);
        } else {
            DisplayBeep(NULL);
        }
        Forbid();
        if (what == ES_GUI_QUIT) {
            Signal(es_commodity, SIGBREAKF_CTRL_C);
        } else if ((SetSignal(0UL, 0UL) & SIGBREAKF_CTRL_F) != 0) {
            /* asked for again while it was closing */
            SetSignal(0UL, SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_F);
            Permit();
            continue;
        }
        es_gui_task = NULL;
        /* No Permit(): the program must not go before we have left it. */
        return 0;
    } while (1);

    AROS_PROCFUNC_EXIT
}

/* Tell the window's process something, if there is one. */
static int es_gui_signal(ULONG signal)
{
    int there;

    Forbid();
    there = es_gui_task != NULL;
    if (there) {
        Signal(es_gui_task, signal);
    }
    Permit();
    return there;
}

int esw_open(void)
{
    char name[256];
    struct Process *process;

    if (es_gui_signal(SIGBREAKF_CTRL_F)) {
        return 1;
    }
    es_commodity = FindTask(NULL);
    es_icon_path[0] = '\0';
    if (!GetProgramName((STRPTR)name, sizeof(name)) || name[0] == '\0') {
        const char *task = es_commodity->tc_Node.ln_Name;

        name[0] = '\0';
        if (task != NULL && strlen(task) < sizeof(name)) {
            strcpy(name, task);
        }
    }
    if (name[0] == '\0' || GetProgramDir() == 0 ||
        !NameFromLock(GetProgramDir(), (STRPTR)es_icon_path,
                      sizeof(es_icon_path)) ||
        !AddPart((STRPTR)es_icon_path, FilePart((STRPTR)name),
                 sizeof(es_icon_path))) {
        es_icon_path[0] = '\0';
    }
    Forbid();
    process = CreateNewProcTags(NP_Entry, (ESTagData)es_gui_process,
                                NP_Name, (ESTagData)"EdgeSnap preferences",
                                NP_StackSize, 65536,
                                TAG_DONE);
    es_gui_task = (struct Task *)process;
    Permit();
    return process != NULL;
}

void esw_hide(void)
{
    es_gui_signal(SIGBREAKF_CTRL_C);
}

void esw_close(void)
{
    while (es_gui_signal(SIGBREAKF_CTRL_C)) {
        Delay(2);
    }
}

#else
/* ------------------------------------------------------------ main */

int main(int argc, char **argv)
{
    static struct ESPrefsGui gui;
    int rc = RETURN_FAIL;

    (void)es_version_cookie;
    if (eso_is_command(argc, argv)) {
        return eso_command(argc, argv);
    }
    CxBase = OpenLibrary("commodities.library", 37);
    if (CxBase == NULL) {
        return RETURN_FAIL;
    }
    es_locale_open();
    if (es_gui_open(&gui)) {
        es_gui_run(&gui);
        es_gui_close(&gui);
        rc = RETURN_OK;
    }
    es_locale_close();
    CloseLibrary(CxBase);
    return rc;
}
#endif
