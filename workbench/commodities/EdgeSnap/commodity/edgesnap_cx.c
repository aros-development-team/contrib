/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * edgesnap_cx.c - the EdgeSnap reference commodity (phase 2).
 *
 * One source for AmigaOS 4.x and MorphOS. ALL drag/snap decisions live
 * in the portable core (core/engine.c state machine,
 * core/registry.c stale-resistant restore): this file is glue, and must
 * never grow a second snapping engine (docs/LLM_GUIDANCE.md). It:
 *
 *   - watches raw mouse events from a commodities CxCustom object
 *     (input.device context: counters + Signal() only);
 *   - feeds the core instantaneous window facts sampled under
 *     LockIBase (usable area is dock/panel aware via core/panels.c);
 *   - executes the core's emitted actions: zone preview (MorphOS:
 *     borderless frame windows; OS4: XOR rectangles on the screen
 *     rastport - OpenWindow during an OS4 ghost-drag is unreliable),
 *     and snaps via ChangeWindowBox with re-validation of possibly
 *     stale window refs;
 *   - provides hotkeys through the same snap path the future
 *     ESnap_SnapWindow() will use, Exchange integration, and a
 *     window-dump diagnostic (ctrl alt d as it comes).
 *
 * Field-proven rules encoded here (see docs/DESIGN.md spike findings):
 * the engine task never blocks on console I/O (buffered log, flushed
 * only when no drag is in flight), and everything Intuition-facing
 * runs in this task, never in the input handler.
 */

#ifdef __amigaos4__
#ifndef __USE_INLINE__
#define __USE_INLINE__
#endif
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <exec/types.h>
#include <exec/ports.h>
#include <exec/tasks.h>
#include <dos/dos.h>       /* RETURN_*, SIGBREAKF_CTRL_C                */
#include <dos/notify.h>    /* StartNotify: prefs that change while we run */
#ifndef ES_PREFS_BUILTIN
#include <dos/dostags.h>   /* SystemTags: the preferences window        */
#endif
#include <dos/rdargs.h>    /* ReadArgs on an ARexx command line         */
#include <devices/inputevent.h>
#include <libraries/commodities.h>
#include <intuition/intuition.h>
#include <intuition/pointerclass.h>   /* POINTERTYPE_* for the seam    */
#include <graphics/layers.h>          /* LAYERS_NOBACKFILL             */
#include <intuition/intuitionbase.h>
#include <intuition/screens.h> /* DrawInfo pens for the preview frame */
#ifdef __amigaos4__
#endif
#include <graphics/view.h>     /* OBP_Precision/PRECISION_GUI          */

#include <workbench/startup.h>
#include <workbench/workbench.h>

#include <rexx/storage.h>  /* the ARexx port: struct RexxMsg, RXCOMM    */
#include <rexx/errors.h>   /* RC_OK, RC_WARN, RC_ERROR                  */

#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/icon.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/commodities.h>
#ifdef __AROS__
/* The base as a plain struct Library, as the other two systems have it. */
#define __REXXSYSLIB_STDLIBBASE__ 1
#endif
#include <proto/rexxsyslib.h>

#ifdef __MORPHOS__
#include <emul/emulregs.h>
#include <emul/emulinterface.h>
#endif

#include "zones.h"
#include "panels.h"
#include "engine.h"
#include "registry.h"
#include "config.h"
#include "cxopt.h"
#ifdef ES_PREFS_BUILTIN
#include "offscreen_sys.h"  /* EdgeSnap OFFSCREEN, from a Shell           */
#include "prefs_window.h"   /* the preferences window, in this program    */
#endif
#if defined(ES_PREFS_IFF)
#include "prefsiff.h"
#endif
#include "edgesnap_version.h"
#include "../prefs/es_locale.h"

/*
 * Which preview frame. Two techniques exist because two families of
 * Intuition exist. Where a window drag keeps the screen's layers
 * locked until release - AmigaOS 4's ghost drag, and AROS's outline
 * drag - a window opened during the drag only appears at release,
 * when we are already closing it: the frame is drawn straight on the
 * screen's RastPort over saved pixels. MorphOS moves windows solid and
 * lets us open real borderless windows, which look after themselves.
 */
#if defined(__amigaos4__)
#define ES_PREVIEW_PIXELS 1
#elif defined(__AROS__)
/*
 * AROS drags a window as an outline drawn in COMPLEMENT mode on the
 * screen (rom/intuition/windowclasses.c), unless IControl's opaque
 * move is on. A frame painted in a solid colour and that outline
 * erase each other wherever they cross. So the frame is an XOR too,
 * and composes with the outline in any order, but the mask is made
 * per pixel as "what is there" XOR "the accent": the first pass turns
 * every pixel of the strips into the accent colour, the second pass
 * with the same mask turns it back. The pixels are read and written
 * through cybergraphics, in the CGX argument order: destination
 * first, the RastPort in the middle, the format last. Reads on AROS
 * go through the software cursor layer (rom/graphics/fakegfxhidd.c),
 * so the mask never contains the pointer.
 */
#define ES_PREVIEW_XOR 1
/*
 * The seam handle stands still for the duration of a seam drag.
 * Elsewhere it is parked as an 8x8 speck under the pointer and follows
 * it; AROS clamps ChangeWindowBox to the window's limits, so the handle
 * kept its full height, and every step of it uncovered a strip of the
 * window below that AROS backfills in pen 0 and the console never
 * repaints: a trail of black bars across the window, which is what
 * testers reported as "black artifacts". Here the handle is left where
 * it is (closing it under a held button froze Intuition, 2026-09-05),
 * its own mouse reports are ignored, the drag is followed through the
 * input counters, and only on release is the handle moved to where the
 * seam now is: one uncovering, inside a window that has just been
 * resized and repaints itself.
 */
#define ES_SEAM_DRAG_BLIND 1
/*
 * And on AROS the seam has no window at all. Even a handle that stands
 * still has to be moved once, on release, to where the seam went, and
 * that one uncovering left a line of pen 0 the console never repainted.
 * The seam is a line drawn on the screen with the frame's technique,
 * lit when the pointer comes near; the press on it is recognised and
 * swallowed by the input handler, so the two windows below never see
 * the click, and the drag runs through the input counters.
 */
#define ES_SEAM_NO_WINDOW 1
static void spike_sl_hide(void);
#include <cybergraphx/cybergraphics.h>
#include <proto/cybergraphics.h>
struct Library *CyberGfxBase;
#define ES_PF_FORMAT RECTFMT_ARGB
#define ES_PF_READ(rp, x, y, buf, mod, w, h) \
    ReadPixelArray((buf), 0, 0, (UWORD)(mod), (rp), (UWORD)(x), (UWORD)(y), \
                   (UWORD)(w), (UWORD)(h), ES_PF_FORMAT)
#define ES_PF_WRITE(buf, mod, rp, x, y, w, h) \
    WritePixelArray((buf), 0, 0, (UWORD)(mod), (rp), (UWORD)(x), (UWORD)(y), \
                    (UWORD)(w), (UWORD)(h), ES_PF_FORMAT)
static void spike_pf_drop_now(void);    /* from the input handler */
#else
#define ES_PREVIEW_WINDOWS 1
#endif

/*
 * The pixel array calls in graphics.library's dialect. Should the
 * pixel technique ever serve a CGX system, remember that cybergraphics
 * takes the arguments in another order: destination first, the
 * RastPort in the middle, the format last.
 */
#ifdef ES_PREVIEW_PIXELS
#include <prefs/icontrol.h>    /* ICB_OPAQUEMOVE: is the frame carried off */
#define ES_PF_FORMAT PIXF_A8R8G8B8
#define ES_PF_READ(rp, x, y, buf, mod, w, h) \
    ReadPixelArray((rp), (ULONG)(x), (ULONG)(y), (buf), 0, 0, (ULONG)(mod), \
                   ES_PF_FORMAT, (ULONG)(w), (ULONG)(h))
#define ES_PF_WRITE(buf, mod, rp, x, y, w, h) \
    WritePixelArray((buf), 0, 0, (ULONG)(mod), ES_PF_FORMAT, (rp), \
                    (x), (y), (ULONG)(w), (ULONG)(h))
#endif
#include "edgesnap.h"

/*
 * Phase 4d: the commodity is a CLIENT of edgesnap.library, not a
 * program that contains it. The two systems reach the same API in
 * their own way - OS4 through an interface (Self is implicit, the
 * SDK's APICALL is __attribute__((libcall))), MorphOS through the
 * ppcinline stubs over the jump table - so every call is written once
 * as ES_CALL(name)(args).
 */
#if defined(ES_STATIC_CORE)
/* The body is linked in and called directly: no library to open. */
#include "edgesnap_static.h"
#define ES_CALL(fn) fn
#elif defined(__AROS__)
/*
 * AROS: the client headers are generated from library/aros/edgesnap.conf
 * by genmodule. The macro flavour is asked for, not the inline one: the
 * prototypes above are the public ones from edgesnap.h, and a static
 * inline of the same name after them would be a second declaration.
 */
#define EDGESNAP_NOLIBINLINE 1
#include <proto/edgesnap.h>
struct Library *EdgeSnapBase;
#define ES_CALL(fn) fn
#elif defined(__amigaos4__)
#include "interfaces/edgesnap.h"
static struct Library *EdgeSnapBase;
static struct EdgeSnapIFace *IEdgeSnap;
#define ES_CALL(fn) IEdgeSnap->fn
#else
#include <ppcinline/edgesnap.h>
struct Library *EdgeSnapBase;
#define ES_CALL(fn) fn
#endif

/*
 * The version of the engine we talk to. With the library it is the one
 * in LIBS:, read from its base once it is open; with the body linked in
 * it is the body's own, fixed when the commodity is built.
 */
#if defined(ES_STATIC_CORE)
#define ES_LIB_VER ES_API_VERSION
#define ES_LIB_REV ES_STATIC_REVISION
#else
#define ES_LIB_VER (EdgeSnapBase->lib_Version)
#define ES_LIB_REV (EdgeSnapBase->lib_Revision)
#endif

static ULONG g_client_id;     /* our registration with the library (2.10) */

/* ---------------------------------------------------------------- tuning */

/* Drag/zone tuning lives in the core (ESEngineConfig defaults). */
#define ES_FRAME_PX        4   /* preview frame thickness                  */
#define ES_DIVIDER_PX     10   /* thickness of the divider handle          */

/* --------------------------------------------------------- library bases */

/* OS4's proto/intuition.h predeclares IntuitionBase as struct Library *;
 * classic/MorphOS code wants struct IntuitionBase *. Match the SDK and go
 * through a typed alias for structure access. */
#ifdef __amigaos4__
struct Library *IntuitionBase;
#else
struct IntuitionBase *IntuitionBase;
#endif
#ifdef __AROS__
#endif
#define ES_IBASE ((struct IntuitionBase *)IntuitionBase)

/* Same story for GfxBase (needed by the preview frame's RectFill). */
#ifdef __amigaos4__
struct Library *GfxBase;
#else
struct GfxBase *GfxBase;
#endif

struct Library *CxBase;
/* For the ARexx port only, and not required: without it there is no
 * port, and everything else works as before. */
struct Library *RexxSysBase;

#ifdef __amigaos4__
struct IntuitionIFace *IIntuition;
struct GraphicsIFace *IGraphics;
struct CommoditiesIFace *ICommodities;
struct RexxSysIFace *IRexxSys;
#endif

#ifdef __MORPHOS__
/* PPC task stack (the shell Stack command only sizes the 68k stack). */
unsigned long __stack = 65536UL;
#endif

/* AmigaDOS stack cookie for lanes that honor it, and the version
 * string the Version command reads - which is where a user on the
 * target system finds out whose software this is. */
/* Arrays, not pointers, and marked used: a cookie only works if the
 * literal actually survives into the binary for Version/the loader to
 * find. As pointers the compiler was free to drop them - and did. */
static const char es_stack_cookie[] __attribute__((used)) =
    "$STACK:65536";
static const char es_version_cookie[] __attribute__((used)) =
    "$VER: EdgeSnap " ES_VERSION " (" ES_VERSION_DATE ") Michele Dipace";

/* ----------------------------------------- input handler <-> main task */

/* How near the pointer must come for the seam to show itself, and how
 * far it must go for the seam to disappear again. The two differ so a
 * pointer resting on the boundary does not blink. */
#define ES_SEAM_SHOW_PX  3
#define ES_SEAM_HIDE_PX 14

/*
 * Written by the CxCustom action in input.device context, read by the main
 * task. Counters (not flags) so fast press+release pairs are not lost.
 */
struct SpikeShared {
    /*
     * Written by us, read by the input handler. engine_task is cleared
     * BEFORE the commodity tree is torn down (see the shutdown
     * protocol in main): an action already in flight must never signal
     * a task that is about to die.
     */
    struct Task * volatile engine_task;
    volatile ULONG armed;   /* 0 = the action must do nothing at all */
    ULONG engine_sigmask;
    volatile ULONG presses;
    /* diagnostics: how often the action ran, and which input classes
     * it saw (index = ie_Class & 15); shown by the window dump */
    volatile ULONG diag_calls;
    volatile ULONG diag_class[16];
    volatile ULONG releases;
    volatile ULONG moves;
    volatile ULONG quals;   /* latest qualifier bits seen with the mouse */
    /* the windowless seam (AROS): the task says when the pointer is on
     * a lit seam, on which screen, and while a seam drag runs; the
     * handler counts the presses it swallowed on our behalf, and keeps
     * where the pointer was on that screen at the latest of them,
     * written before the count that tells the task */
    volatile ULONG seam_hot;
    struct Screen * volatile seam_scr;
    volatile LONG seam_left, seam_top, seam_right, seam_bottom;
    volatile ULONG seam_dragging;
    volatile ULONG seam_grabs;
    volatile WORD seam_press_x;
    volatile WORD seam_press_y;
    volatile LONG raw_dx;          /* the mouse's own travel, summed  */
    volatile LONG raw_dy;          /* (relative devices only)         */
};

static struct SpikeShared g_shared;

/*
 * CxCustom action. RULES: no Intuition calls, no allocations, no waiting.
 * Bump a counter, Signal() the main task, get out.
 */
static void spike_cx_action(CxMsg *msg, CxObj *obj)
{
    struct InputEvent *ie;
    struct Task *engine;

    (void)obj;
    if (!g_shared.armed) {
        return; /* shutting down: touch nothing */
    }
    g_shared.diag_calls++;
    if (CxMsgType(msg) != CXM_IEVENT) {
        return;
    }
    ie = (struct InputEvent *)CxMsgData(msg);
    if (ie == NULL) {
        return;
    }
    /* Diagnostics only: which classes reach us. Written so that a port
     * where the mouse speaks another dialect (AROS with a USB tablet,
     * 2026-09-03) shows its hand in the window dump instead of
     * leaving 'drag not detected' to be guessed at. */
    g_shared.diag_class[ie->ie_Class & 15]++;
    /*
     * Motion is not always RAWMOUSE. A USB tablet on AROS reports every
     * move as IECLASS_NEWPOINTERPOS and only the buttons as RAWMOUSE
     * (measured 2026-09-03: 461 pointer events to 2 raw ones in one
     * drag), so a handler that counts moves on RAWMOUSE alone never
     * sees the drag. The engine reads the pointer from the screen, not
     * from the event, so 'the pointer moved' is all we need to know.
     */
    if (ie->ie_Class == IECLASS_NEWPOINTERPOS ||
        ie->ie_Class == IECLASS_POINTERPOS) {
        g_shared.quals = ie->ie_Qualifier;
        g_shared.moves++;
        engine = g_shared.engine_task;
        if (engine != NULL && g_shared.armed) {
            Signal(engine, g_shared.engine_sigmask);
        }
        return;
    }
    if (ie->ie_Class != IECLASS_RAWMOUSE) {
        return;
    }
    g_shared.quals = ie->ie_Qualifier;
    if (ie->ie_Code == IECODE_LBUTTON) {
#ifdef ES_SEAM_NO_WINDOW
        /* Only while the lit seam's screen is in front: with another
         * one there, nothing has put the line out if the pointer has
         * not moved since, and the click belongs to that screen. A
         * few reads and compares, no call; seam_hot first, as the task
         * sets seam_scr and the lit strip's bounds before it. A late
         * task must not let a press far from the strip grab the seam. */
        struct Screen *scr = g_shared.seam_hot ? g_shared.seam_scr : NULL;

        if (scr != NULL && ES_IBASE->FirstScreen == scr &&
            scr->MouseX >= g_shared.seam_left - ES_SEAM_HIDE_PX &&
            scr->MouseX <= g_shared.seam_right + ES_SEAM_HIDE_PX &&
            scr->MouseY >= g_shared.seam_top - ES_SEAM_HIDE_PX &&
            scr->MouseY <= g_shared.seam_bottom + ES_SEAM_HIDE_PX) {
            /* the seam is ours: a NULL event is one Intuition ignores,
             * so the two windows below never see this click */
            ie->ie_Class = IECLASS_NULL;
            /* where the press was, which the task may come to only
             * after the pointer has gone on: two reads, no call, and
             * before the count, so the task never finds a grab whose
             * place is not there yet */
            g_shared.seam_press_x = scr->MouseX;
            g_shared.seam_press_y = scr->MouseY;
            g_shared.seam_grabs++;
        }
#endif
        g_shared.presses++;
    } else if (ie->ie_Code == (IECODE_LBUTTON | IECODE_UP_PREFIX)) {
#ifdef ES_SEAM_NO_WINDOW
        if (g_shared.seam_dragging) {
            ie->ie_Class = IECLASS_NULL;   /* the press was ours too */
        }
#endif
#ifdef ES_PREVIEW_XOR
        /*
         * Ahead of Intuition, which sits lower in the chain and moves
         * the window on this very event: a frame taken down after that
         * inverts pixels the move has just repainted. The masked path
         * reads and writes the strips with ReadPixelArray and
         * WritePixelArray; the plain path fills them, both under Forbid.
         * This is the one exception to the handler rule, recorded in
         * docs/DESIGN.md.
         */
        spike_pf_drop_now();
#endif
        g_shared.releases++;
    } else if (ie->ie_Code == IECODE_NOBUTTON) {
        /* a relative device reports how far the mouse went, whether
         * or not Intuition let the pointer follow: that is what tells
         * a pinned pointer from one that stopped */
        g_shared.raw_dx += ie->ie_X;
        g_shared.raw_dy += ie->ie_Y;
        g_shared.moves++;
    } else {
        return;
    }
    /* one read: our task may be clearing this pointer right now */
    engine = g_shared.engine_task;
    if (engine != NULL && g_shared.armed) {
        Signal(engine, g_shared.engine_sigmask);
    }
}

#ifdef __MORPHOS__
/*
 * MorphOS calls commodities custom actions through the 68k ABI (CxMsg in
 * a0, CxObj in a1), so native PPC code needs an EmulLibEntry gate.
 */
static void spike_cx_action_gate(void)
{
    CxMsg *msg = (CxMsg *)REG_A0;
    CxObj *obj = (CxObj *)REG_A1;

    spike_cx_action(msg, obj);
}

static struct EmulLibEntry spike_cx_trap = {
    TRAP_LIB, 0, (void (*)(void))spike_cx_action_gate
};

#define ES_CX_ACTION ((APTR)&spike_cx_trap)
#else
#define ES_CX_ACTION ((APTR)spike_cx_action)
#endif

/*
 * Started from Workbench (from WBStartup, which is the point of this
 * program) there is no console at all. Everything the user is meant to
 * read goes through spike_out(), which falls silent then - the
 * commodity's face is Exchange, not a shell.
 */
static int g_quit_mode;   /* QUIT argument: stop a running instance */

/*
 * How QUIT reaches the instance that is already running. Commodities
 * only get told THAT another instance tried to start (CXCMD_UNIQUE),
 * never why - and "any second launch stops the first" is too sharp an
 * edge: a stray Run in User-Startup, or a second double-click, would
 * silently disable EdgeSnap. So the asking instance leaves a note in
 * ENV: first, and the running one quits only if it finds it.
 */
#if !defined(ES_QUIT_BROKER)
#define ES_QUIT_VAR "EdgeSnap.quit"

static int spike_quit_requested(void)
{
    char buf[8];

    if (GetVar((STRPTR)ES_QUIT_VAR, (STRPTR)buf, (LONG)sizeof(buf),
               GVF_GLOBAL_ONLY) < 0) {
        return 0;
    }
    DeleteVar((STRPTR)ES_QUIT_VAR, GVF_GLOBAL_ONLY);
    return 1;
}
#endif /* !ES_QUIT_BROKER */

/*
 * ES_QUIT_BROKER (the AROS builds): no note in ENV: at all. AROS's
 * commodities.library has BrokerCommand() in its public interface, so
 * QUIT names the running broker and hands it CXCMD_KILL - the same
 * message Exchange sends when the user removes it there. Nothing is
 * left behind, and nothing depends on ENV: being writable.
 */
static int g_quiet;

/* --------------------------------------------------- non-blocking log */

/*
 * Field lesson (OS4, 2026-08-26): the engine once printf'd straight to
 * its shell console. Dragging THAT shell window freezes console output
 * on OS4, so the first zone print blocked the engine for the rest of
 * the drag: zones went stale and the preview never opened. Engine-path
 * messages land here and reach the console only when no drag is in
 * flight. The library phase inherits the rule: the engine never blocks
 * on I/O.
 */

/*
 * Second lesson, paid for a year's worth of confusion in one day
 * (2026-09-01): a log that floods DESTROYS the evidence. A diagnostic
 * line left in the divider path filled these 64 slots, so the lines
 * that mattered - "drag detected", "zone -> right", "snap ..." - were
 * dropped, and a field video read as "the engine never sees the drag"
 * when the engine was working perfectly. A whole investigation went
 * after dock detection because of it.
 *
 * The rule that follows: nothing on a path that repeats logs by
 * default. If a line cannot justify appearing once per mouse release,
 * it does not belong here at all.
 */

#define ES_LOG_LINES 64
#define ES_LOG_CHARS 160

static char g_log_buf[ES_LOG_LINES][ES_LOG_CHARS];
static int g_log_count;
static int g_log_dropped;

static void spike_log(const char *fmt, ...)
{
    va_list ap;

    if (g_log_count >= ES_LOG_LINES) {
        g_log_dropped++;
        return;
    }
    va_start(ap, fmt);
    vsprintf(g_log_buf[g_log_count], fmt, ap); /* short, fixed formats */
    va_end(ap);
    g_log_count++;
}

static void spike_log_flush(void)
{
    int i;

    if (!g_quiet) {
        for (i = 0; i < g_log_count; i++) {
            fputs(g_log_buf[i], stdout);
        }
        if (g_log_dropped > 0) {
            printf("edgesnap: (%d log lines dropped)\n", g_log_dropped);
        }
        if (g_log_count > 0 || g_log_dropped > 0) {
            fflush(stdout);
        }
    }
    g_log_count = 0;
    g_log_dropped = 0;
}

/* ---------------------------------------------------------- preferences */

/*
 * Preferences live in the portable core (core/config.c): one KEY=VALUE
 * parser serves both sources, because on Amiga they have the same
 * shape - lines of an ENV(ARC): file and, later, Workbench tooltypes.
 * This glue only reads bytes and reports what the parser rejected; a
 * bad line never aborts the load, so a truncated prefs file cannot
 * leave the user without snapping.
 */

static void spike_out(const char *fmt, ...)
{
    va_list ap;

    if (g_quiet) {
        return;
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

#define ES_PREFS_ENV    "ENV:EdgeSnap.prefs"
#define ES_PREFS_ENVARC "ENVARC:EdgeSnap.prefs"

static ESConfig g_cfg;
static ESHotkeys g_keys;
static CxObj *g_broker;   /* ours, once CxBroker has given it */
/* CX_PRIORITY: the broker's priority, from the same places as the
 * settings (see core/cxopt.h). Only the commodity knows about it. */
static int g_cx_pri = ES_CX_PRI_DEFAULT;
static int g_cx_popup;    /* CX_POPUP: open the preferences at the start */
static struct MsgPort *g_hotkey_port;
static CxObj *g_hotkey_filter[ES_HOTKEY_COUNT];

static void spike_hotkeys_rebuild(void);
static void spike_hotkeys_print(void);

/*
 * Kept so the settings can be loaded again while running: a
 * preferences window writes ENV:EdgeSnap.prefs and we notice, but
 * whatever the user asked for on the command line at startup still
 * has to win afterwards, exactly as it did the first time.
 */
static int g_argc;
static char **g_argv;

static void spike_config_line(const char *line, const char *src)
{
    int rc = es_cx_priority_line(line, &g_cx_pri);

    if (rc == 0) {
        rc = es_cx_popup_line(line, &g_cx_popup);
    }
    if (rc < 0) {
        spike_out("edgesnap: %s: bad value: %s\n", src, line);
        return;
    }
    if (rc > 0) {
        return;
    }
    rc = es_prefs_line(&g_cfg, &g_keys, line);
    if (rc == ES_ERR_UNSUPPORTED) {
        spike_out("edgesnap: %s: unknown setting: %s\n", src, line);
    } else if (rc != ES_OK) {
        spike_out("edgesnap: %s: bad value: %s\n", src, line);
    }
}

#if defined(ES_PREFS_IFF)
/*
 * AROS: the file is a FORM PREF around the settings lines, as the
 * preferences window saves it (core/prefsiff.h), or the old plain text
 * - the installer's template, an editor, an earlier EdgeSnap. Read
 * whole, then split into lines; a line longer than the buffer is cut.
 * An IFF file of someone else's counts as no file, so the archived
 * copy is tried next, as the preferences window does.
 */
static char g_prefs_file[4096 + ES_PREFS_IFF_OVERHEAD];

static int spike_config_load_file(const char *path)
{
    BPTR fh;
    LONG got;
    const char *text;
    char line[160];
    int len, at, n;

    fh = Open((STRPTR)path, MODE_OLDFILE);
    if (!fh) {
        return 0;
    }
    got = Read(fh, g_prefs_file, (LONG)sizeof(g_prefs_file));
    Close(fh);
    if (got <= 0) {
        return 1;
    }
    if (got == (LONG)sizeof(g_prefs_file)) {
        /* The preferences window reads no more either. */
        spike_out("edgesnap: %s: longer than %ld bytes, the rest is "
                  "ignored\n", path, (long)got);
    }
    text = es_prefs_iff_text(g_prefs_file, (int)got, &len);
    if (text == NULL) {
        spike_out("edgesnap: %s: no EdgeSnap settings in this IFF file\n",
                  path);
        return 0;
    }
    n = 0;
    for (at = 0; at < len; at++) {
        if (n < (int)sizeof(line) - 1) {
            line[n++] = text[at];
        }
        if (text[at] == '\n') {
            line[n] = '\0';
            spike_config_line(line, path);
            n = 0;
        }
    }
    if (n > 0) {
        line[n] = '\0';
        spike_config_line(line, path);
    }
    return 1;
}
#else
static int spike_config_load_file(const char *path)
{
    BPTR fh;
    char line[160];

    fh = Open((STRPTR)path, MODE_OLDFILE);
    if (!fh) {
        return 0;
    }
    while (FGets(fh, (STRPTR)line, (unsigned long)sizeof(line)) != 0) {
        spike_config_line(line, path);
    }
    Close(fh);
    return 1;
}
#endif

/*
 * Started from Workbench - which is how it runs when installed in
 * WBStartup - the settings come from the icon's tooltypes. They are
 * KEY=VALUE like everything else, so the same parser reads them; an
 * entry in parentheses is disabled by Amiga convention and skipped,
 * and DONOTWAIT belongs to Workbench, not to us.
 */
static void spike_config_tooltypes(struct WBStartup *wbs)
{
    struct Library *IconBase;
    struct DiskObject *dob;
    struct WBArg *arg;
    BPTR olddir;
    STRPTR *tt;
#ifdef __amigaos4__
    struct IconIFace *IIcon;
#endif

    if (wbs == NULL || wbs->sm_NumArgs < 1 || wbs->sm_ArgList == NULL) {
        return;
    }
    IconBase = OpenLibrary("icon.library", 36);
    if (IconBase == NULL) {
        return;
    }
#ifdef __amigaos4__
    IIcon = (struct IconIFace *)GetInterface(IconBase, "main", 1, NULL);
    if (IIcon == NULL) {
        CloseLibrary(IconBase);
        return;
    }
#endif
    arg = &wbs->sm_ArgList[0];
#ifdef __amigaos4__
    olddir = SetCurrentDir(arg->wa_Lock);
#else
    olddir = CurrentDir(arg->wa_Lock);
#endif
    dob = GetDiskObject((STRPTR)arg->wa_Name);
    if (dob != NULL) {
        for (tt = dob->do_ToolTypes; tt != NULL && *tt != NULL; tt++) {
            const char *entry = (const char *)*tt;

            if (entry[0] == '\0' || entry[0] == '(') {
                continue; /* disabled by convention */
            }
            if (entry[0] == 'D' && entry[1] == 'O' && entry[2] == 'N') {
                continue; /* DONOTWAIT is Workbench's, not ours */
            }
            spike_config_line(entry, "tooltype");
        }
        FreeDiskObject(dob);
    }
#ifdef __amigaos4__
    SetCurrentDir(olddir);
#else
    CurrentDir(olddir);
#endif
#ifdef __amigaos4__
    DropInterface((struct Interface *)IIcon);
#endif
    CloseLibrary(IconBase);
}

/*
 * ENV: holds the live settings, ENVARC: the archived ones: prefer the
 * live copy, like every other Amiga preferences client. What the user
 * asked for THIS launch - Shell arguments, or the icon's tooltypes -
 * wins over the file.
 */
static int spike_arg_is(const char *arg, const char *word)
{
    int i;

    for (i = 0; word[i] != '\0'; i++) {
        char c = arg[i];

        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        if (c != word[i]) {
            return 0;
        }
    }
    return arg[i] == '\0';
}

static void spike_config_load(int argc, char **argv)
{
    int i;

    g_argc = argc;
    g_argv = argv;

    g_cx_pri = ES_CX_PRI_DEFAULT;
    g_cx_popup = 0;
    es_config_defaults(&g_cfg);
    es_hotkeys_defaults(&g_keys);
    if (!spike_config_load_file(ES_PREFS_ENV)) {
        spike_config_load_file(ES_PREFS_ENVARC);
    }
    if (argc == 0) {
        /* Workbench start: argv is the WBStartup message, and there is
         * no console to talk to. */
        g_quiet = 1;
        spike_config_tooltypes((struct WBStartup *)argv);
        return;
    }
    for (i = 1; i < argc; i++) {
        /* QUIT is a verb, not a setting: it asks a running EdgeSnap to
         * stop and starts nothing. It is what an installer runs before
         * replacing the files, so that the old library can be flushed
         * out of memory without the user rebooting. */
        if (spike_arg_is(argv[i], "QUIT")) {
            g_quit_mode = 1;
            continue;
        }
        spike_config_line(argv[i], "argument");
    }
}

/* ------------------------------------------- library-side declarations */

/* The preview frame must not be mistaken for a dock by the panel scan
 * (it is thin, edge-flush and long - exactly a dock's shape), so the
 * frontend hands its frame windows to the library; defined with the
 * preview below. */
static int spike_is_preview_win(struct Window *w);
static void spike_publish_ignored(void);

/* -------------------------------------------------------- zone preview */

/*
 * Aero/macOS-style "where will it land" feedback while dragging: a frame
 * of four thin borderless windows outlining the target rectangle.
 *
 * Why not a translucent window: WA_Opaqueness needs compositing, which the
 * QEMU sm501 has no chance of providing, and the MorphOS equivalent tag
 * differs. Four 4px bars work on any screen of both OSes, like the classic
 * outline drag of old. The translucent fill can become a compositing-only
 * upgrade later.
 *
 * The bars open non-activating and with no IDCMP, so they disturb neither
 * Intuition's drag nor our ActiveWindow-based heuristic; zone changes just
 * close and reopen them (cheap, and avoids async-resize repaint races).
 * With solid window dragging (the default on both OSes) opening windows
 * mid-drag is fine; with outline drag mode OpenWindow would block until
 * release, so the preview simply would not show - no harm.
 */

/*
 * One accent colour for everything EdgeSnap draws - the preview frame
 * and the seam - obtained once, at startup, and kept.
 *
 * Not per drawing: ObtainBestPen fails while Intuition is dragging a
 * window, and the fallback is FILLPEN, a grey almost identical to the
 * Workbench background. That is how the preview frame came to be drawn
 * and invisible for an afternoon.
 *
 * The pen is kept, but THE SCREEN IS NOT HELD. A locked public screen
 * cannot be closed, and closing the Workbench screen is exactly what
 * Intuition does to change its screenmode: holding the lock for our
 * whole run made EdgeSnap block screenmode changes for as long as it
 * was running (field report, 2026-08-31). We lock for the instants we
 * need it and re-check, between drags, whether the screen under us was
 * replaced - see spike_accent_recheck().
 */
static struct Accent {
    struct Screen *scr;
    struct ColorMap *cm;
    LONG pen;
    int ok;
} g_accent;

static void spike_accent_take(struct Screen *scr)
{
    g_accent.scr = scr;
    g_accent.cm = scr->ViewPort.ColorMap;
    g_accent.pen = ObtainBestPen(g_accent.cm, 0x22222222UL, 0x88888888UL,
                                 0xFFFFFFFFUL, OBP_Precision,
                                 PRECISION_GUI, TAG_DONE);
    if (g_accent.pen != -1) {
        g_accent.ok = 1;
        return;
    }
    {
        struct DrawInfo *dri = GetScreenDrawInfo(scr);

        g_accent.ok = 0;
        g_accent.pen = 3;
        if (dri != NULL) {
            if (dri->dri_NumPens > FILLPEN) {
                g_accent.pen = dri->dri_Pens[FILLPEN];
            }
            FreeScreenDrawInfo(scr, dri);
        }
    }
}

static int spike_accent_init(void)
{
    struct Screen *scr = LockPubScreen(NULL);

    if (scr == NULL) {
        return 0;
    }
    spike_accent_take(scr);
    UnlockPubScreen(NULL, scr);
    return 1;
}

static void spike_accent_free(void)
{
    struct Screen *scr = LockPubScreen(NULL);

    /* Release only into the colormap we actually took the pen from: if
     * the screen was replaced while we ran, that colormap is gone. */
    if (g_accent.ok && scr != NULL && scr == g_accent.scr) {
        ReleasePen(g_accent.cm, (ULONG)g_accent.pen);
    }
    g_accent.ok = 0;
    g_accent.scr = NULL;
    if (scr != NULL) {
        UnlockPubScreen(NULL, scr);
    }
}

/*
 * Between drags: has the public screen been replaced under us, and do
 * we still owe ourselves a proper pen? Both are cheap to answer and
 * neither is safe to ask in the middle of a drag.
 */
static void spike_screen_changed(int replaced);

static void spike_accent_recheck(void)
{
    struct Screen *scr = LockPubScreen(NULL);

    if (scr == NULL) {
        return;
    }
    if (scr != g_accent.scr) {
        /* The old screen is gone and its colormap with it, so the pen
         * is forgotten rather than released into freed memory. */
        g_accent.ok = 0;
        spike_accent_take(scr);
        spike_screen_changed(1);
    } else if (!g_accent.ok) {
        /* We are on the FILLPEN fallback because ObtainBestPen failed
         * mid-drag. No drag is in flight now: try again. */
        spike_accent_take(scr);
        spike_screen_changed(0);   /* same screen: keep what is drawn */
    }
    UnlockPubScreen(NULL, scr);
}

struct Preview {
    struct Window *bars[4];
    int visible;
    ESRect rect;
    /* accent pen obtained per preview session; the colormap pointer is
     * only used between show and hide (a drag lasts seconds, and the
     * screen cannot close while windows live on it). */
    struct ColorMap *pen_cm;
    LONG pen;
    int pen_obtained;
};

static struct Preview g_preview;

/* Tell the library which windows its panel scan must ignore: our own
 * frame bars have exactly a dock's shape. The OS4 frame is drawn XOR
 * on the screen, so there is nothing to ignore there. */
static struct Window *g_divider;   /* forward: defined with the divider */
static struct Window *g_selector;  /* forward: defined with the selector */

static void spike_publish_ignored(void)
{
    struct Window *mine[6];
    int n = 0;

#ifdef ES_PREVIEW_WINDOWS
    int i;

    for (i = 0; i < 4; i++) {
        mine[n++] = g_preview.bars[i];
    }
#endif
    mine[n++] = g_divider;
    mine[n++] = g_selector;
    ES_CALL(ESnap_IgnoreWindows)(mine, (ULONG)n);
}

#if defined(ES_PREVIEW_PIXELS) || defined(ES_PREVIEW_XOR)
/*
 * The frame on AmigaOS 4, and why it is drawn straight onto the screen.
 *
 * While Intuition drags a window, another program's window operations
 * do not take effect until the button is released - opening a window,
 * moving one, bringing one to front. Measured twice, in August and
 * again on 2026-08-29: the four-bar frame that MorphOS uses is placed
 * correctly (the log says so) and stays invisible for the whole drag,
 * even where no window covers it. So on OS4 the frame has to be drawn
 * on the screen's RastPort, which bypasses layers.
 *
 * The first version drew it in COMPLEMENT, the way Intuition draws its
 * own feedback. That works anywhere without knowing the background,
 * and it looks it: COMPLEMENT inverts what is underneath, so over a
 * picture backdrop the frame comes out a different colour on every
 * pixel, and there is no way to repair it when something paints over
 * it - drawing it again would erase it.
 *
 * So: save the pixels under the four strips, fill them with one solid
 * accent colour, and put the pixels back when the frame goes. A solid
 * fill is idempotent, which is what makes the frame repairable - it is
 * refilled on every engine step, so anything that painted over it is
 * covered again straight away.
 *
 * What this still cannot do: if the content under a strip changed
 * while the frame was up (the dragged window passing beneath it), the
 * pixels put back are the old ones. The snap that follows repaints
 * everything, so it is only visible when a drag ends in no zone at all.
 */
static struct PreviewFrame {
    int drawn;
    ESRect rect;
    struct Screen *scr;      /* pubscreen-locked while drawn */
    LONG pen;
    int pen_ok;
    struct ColorMap *cm;
    UBYTE *saved[4];         /* the pixels each strip covered; XOR: scratch */
    UBYTE *mask[4];          /* XOR: per pixel, what was there XOR accent */
    UBYTE accent[4];         /* XOR: the accent as the bytes of an ARGB pixel */
    int plain;               /* XOR: this frame is a plain inversion */
    int shallow;             /* XOR: fewer than 24 bits, reads are lossy */
    int said_plain;          /* XOR: the fallback was logged once */
    int trust;               /* XOR: reads round-trip? -1 not probed yet */
    ESRect strip[4];
    int strips;
} g_pf;

#define ES_PF_BPP 4          /* PIXF_A8R8G8B8 */

static void spike_pf_strips(const ESRect *r, ESRect *strip, int *count)
{
    int t = ES_FRAME_PX;

    if (r->w < 2 * t || r->h < 2 * t) {
        t = 1;
    }
    strip[0].x = r->x;              strip[0].y = r->y;
    strip[0].w = r->w;              strip[0].h = t;
    strip[1].x = r->x;              strip[1].y = r->y + r->h - t;
    strip[1].w = r->w;              strip[1].h = t;
    strip[2].x = r->x;              strip[2].y = r->y + t;
    strip[2].w = t;                 strip[2].h = r->h - 2 * t;
    strip[3].x = r->x + r->w - t;   strip[3].y = r->y + t;
    strip[3].w = t;                 strip[3].h = r->h - 2 * t;
    *count = (strip[2].h > 0) ? 4 : 2;
}

/* Free the strip buffers. Task context only: the input handler may
 * take the frame down, but it leaves the buffers to the task. */
static void spike_pf_free_buffers(void)
{
    int i;

    for (i = 0; i < 4; i++) {
        if (g_pf.saved[i] != NULL) {
            FreeVec(g_pf.saved[i]);
            g_pf.saved[i] = NULL;
        }
        if (g_pf.mask[i] != NULL) {
            FreeVec(g_pf.mask[i]);
            g_pf.mask[i] = NULL;
        }
    }
}

#ifndef ES_PREVIEW_XOR
/* Paint the four strips in the accent colour. Called again on every
 * engine step: a solid fill can be repeated, which is the whole reason
 * for not using COMPLEMENT here. */
static void spike_pf_paint(void)
{
    struct RastPort rp;
    int i;

    rp = g_pf.scr->RastPort;   /* a copy: leave the screen's own alone */
    SetAPen(&rp, (ULONG)g_pf.pen);
    SetDrMd(&rp, JAM1);
    for (i = 0; i < g_pf.strips; i++) {
        RectFill(&rp, g_pf.strip[i].x, g_pf.strip[i].y,
                 g_pf.strip[i].x + g_pf.strip[i].w - 1,
                 g_pf.strip[i].y + g_pf.strip[i].h - 1);
    }
}
#else
/* The accent colour as the four bytes of an ARGB pixel. */
static void spike_pf_accent_bytes(void)
{
    ULONG rgb[3];

    if (g_pf.scr == NULL) {
        return;
    }
    GetRGB32(g_pf.scr->ViewPort.ColorMap, (ULONG)g_pf.pen, 1, rgb);
    g_pf.accent[0] = 0xFF;
    g_pf.accent[1] = (UBYTE)(rgb[0] >> 24);
    g_pf.accent[2] = (UBYTE)(rgb[1] >> 24);
    g_pf.accent[3] = (UBYTE)(rgb[2] >> 24);
    /* on 15 and 16 bits a written colour does not read back as itself */
    g_pf.shallow = GetBitMapAttr(g_pf.scr->RastPort.BitMap, BMA_DEPTH) < 24;
    g_pf.trust = -1;             /* a new screen: probe again */
    {
        /* EDGESNAP_FRAME_PLAIN in ENV: forces the plain inversion, so
         * the path a driver with untrusted reads takes can be tried on
         * a driver whose reads are fine. A test hook, not a setting. */
        char buf[8];

        if (GetVar("EDGESNAP_FRAME_PLAIN", buf, sizeof(buf), 0) > 0) {
            g_pf.trust = 0;
        }
    }
}

/*
 * One pass over a strip: read what is there, XOR it with the strip's
 * mask, write it back. The first pass paints the accent, the second
 * one restores. Called under Forbid, from the task or from the input
 * handler; nothing in here allocates or waits. Should the read fail
 * here, the scratch still holds what the first pass wrote, and XORing
 * that with the mask gives back what was there before the frame.
 */
static void spike_pf_xor_strip(int i)
{
    const ESRect *st = &g_pf.strip[i];
    UBYTE *p = g_pf.saved[i];
    const UBYTE *m = g_pf.mask[i];
    ULONG n = (ULONG)(st->w * st->h * ES_PF_BPP), k;

    if (p == NULL || m == NULL) {
        return;
    }
    ES_PF_READ(&g_pf.scr->RastPort, st->x, st->y, p, st->w * ES_PF_BPP,
               st->w, st->h);
    for (k = 0; k < n; k++) {
        p[k] ^= m[k];
    }
    ES_PF_WRITE(p, st->w * ES_PF_BPP, &g_pf.scr->RastPort, st->x, st->y,
                st->w, st->h);
}

/*
 * The plain inversion, for a screen the mask cannot serve: fewer than
 * 24 bits, where a written colour does not read back as itself, or a
 * driver whose reads return nothing. Drawn twice it is gone, and it
 * composes with Intuition's outline all the same; only the colour is
 * whatever the inverse of the background is.
 */
static void spike_pf_invert(void)
{
    struct RastPort rp;
    int i;

    rp = g_pf.scr->RastPort;   /* a copy: leave the screen's own alone */
    SetDrMd(&rp, COMPLEMENT);
    for (i = 0; i < g_pf.strips; i++) {
        RectFill(&rp, g_pf.strip[i].x, g_pf.strip[i].y,
                 g_pf.strip[i].x + g_pf.strip[i].w - 1,
                 g_pf.strip[i].y + g_pf.strip[i].h - 1);
    }
}
#endif

#ifdef ES_PREVIEW_XOR
/*
 * Do reads round-trip on this screen? Decided BEFORE anything
 * irreversible is written, and once per screen. The masked frame reads
 * the pixels under a strip, paints the accent over them and gives them
 * back from what it read: on a driver whose reads return zeros or
 * garbage, what it gives back is garbage, and the fallback that then
 * "takes the accent off" writes the same garbage. That is what a tester
 * on the NVIDIA Nouveau driver saw: thin lines left on the desktop
 * after every drag, once for each strip of the frame (2026-09-07). The
 * probe uses nothing but COMPLEMENT, which the second pass undoes bit
 * for bit whatever the reads do: invert a strip, read it, invert it
 * back, read again. Reads are trusted only when the two reads are each
 * other's inverse in every colour byte; zeros, a constant, or a stale
 * copy all fail. Task context; the strip is the frame's own.
 */
static int spike_pf_reads_trusted(const ESRect *st)
{
    struct RastPort rp;
    UBYTE *a, *b;
    ULONG n, k;
    int ok = 1;

    if (g_pf.trust >= 0) {
        return g_pf.trust;
    }
    if (g_pf.scr == NULL || st->w <= 0 || st->h <= 0) {
        return 0;
    }
    n = (ULONG)(st->w * st->h * ES_PF_BPP);
    a = (UBYTE *)AllocVec(n, MEMF_ANY);
    b = (UBYTE *)AllocVec(n, MEMF_ANY);
    if (a == NULL || b == NULL) {
        if (a != NULL) {
            FreeVec(a);
        }
        if (b != NULL) {
            FreeVec(b);
        }
        return 0;                /* no memory: the inversion needs none */
    }
    rp = g_pf.scr->RastPort;     /* a copy: leave the screen's own alone */
    SetDrMd(&rp, COMPLEMENT);
    Forbid();
    ES_PF_READ(&g_pf.scr->RastPort, st->x, st->y, a, st->w * ES_PF_BPP,
               st->w, st->h);
    RectFill(&rp, st->x, st->y, st->x + st->w - 1, st->y + st->h - 1);
    ES_PF_READ(&g_pf.scr->RastPort, st->x, st->y, b, st->w * ES_PF_BPP,
               st->w, st->h);
    RectFill(&rp, st->x, st->y, st->x + st->w - 1, st->y + st->h - 1);
    Permit();
    for (k = 0; k < n; k++) {
        if ((k & 3) != 0 && (UBYTE)(a[k] ^ b[k]) != 0xFF) {
            ok = 0;              /* alpha is not compared */
            break;
        }
    }
    FreeVec(a);
    FreeVec(b);
    g_pf.trust = ok;
    return ok;
}
#endif

/* Repair the frame (pixel technique only: an XOR frame is never
 * painted over by the outline drag, the two compose). */
static void spike_pf_fill(void)
{
#ifndef ES_PREVIEW_XOR
    if (g_pf.drawn) {
        spike_pf_paint();
    }
#endif
}

#ifdef ES_PREVIEW_XOR
/*
 * After a masked frame has come down, the scratch of every strip holds
 * what the second pass wrote, which is what was there before the
 * frame. Read the strips once more and compare: a difference means the
 * erase did not land, or landed elsewhere, on this driver. Task
 * context only, and the finding is only logged, never repaired: the
 * window may have moved since, and then the difference is legitimate.
 */
static void spike_pf_check_erased(void)
{
    static int said;
    int i;
    ULONG diff = 0, n_total = 0;

    if (said || g_pf.drawn || g_pf.plain || g_pf.scr == NULL) {
        return;
    }
    for (i = 0; i < g_pf.strips; i++) {
        const ESRect *st = &g_pf.strip[i];
        const UBYTE *want = g_pf.saved[i];
        UBYTE *m = g_pf.mask[i];    /* reused as the read buffer */
        ULONG n = (ULONG)(st->w * st->h * ES_PF_BPP), k;

        if (want == NULL || m == NULL) {
            continue;
        }
        ES_PF_READ(&g_pf.scr->RastPort, st->x, st->y, m, st->w * ES_PF_BPP,
                   st->w, st->h);
        for (k = 0; k < n; k++) {
            if ((k & 3) != 0 && m[k] != want[k]) {
                diff++;
            }
        }
        n_total += n;
    }
    if (diff != 0) {
        said = 1;
        spike_log("edgesnap: frame: after the erase %lu of %lu bytes differ "
                  "from what was there (window moved, or the erase did not "
                  "land)\n", (unsigned long)diff, (unsigned long)n_total);
    }
}
#endif

static void spike_pf_hide(void)
{
#ifdef ES_PREVIEW_XOR
    spike_pf_drop_now();       /* the second pass takes it away */
    spike_pf_check_erased();   /* diagnostics for the drivers we cannot see */
    spike_pf_free_buffers();   /* task context: the handler leaves them */
#else
    int i;

    if (!g_pf.drawn) {
        return;
    }
    for (i = 0; i < g_pf.strips; i++) {
        if (g_pf.saved[i] != NULL) {
            ES_PF_WRITE(g_pf.saved[i], g_pf.strip[i].w * ES_PF_BPP,
                        &g_pf.scr->RastPort, g_pf.strip[i].x, g_pf.strip[i].y,
                        g_pf.strip[i].w, g_pf.strip[i].h);
            FreeVec(g_pf.saved[i]);
            g_pf.saved[i] = NULL;
        }
    }
    g_pf.drawn = 0;
#endif
}

#ifdef ES_PREVIEW_XOR
/*
 * Take the XOR frame down, from whichever context asks first: the
 * engine task at the end of a drag, or the input handler on the
 * release event, which on AROS comes before Intuition moves the
 * window. Forbid keeps the two from interleaving: the handler runs in
 * input.device's task, and a task cannot be switched to while another
 * is forbidden. The flag and the drawing change together. The masked
 * path reads and writes the strips with ReadPixelArray and WritePixelArray;
 * the plain path fills them, both under Forbid. This is the one exception
 * to the input handler rule, recorded in docs/DESIGN.md.
 */
static void spike_pf_drop_now(void)
{
    int i;

    Forbid();
    if (g_pf.drawn && g_pf.scr != NULL) {
        if (g_pf.plain) {
            spike_pf_invert();
        } else {
            for (i = 0; i < g_pf.strips; i++) {
                spike_pf_xor_strip(i);
            }
        }
        g_pf.drawn = 0;
    }
    Permit();
}
#endif

/*
 * Forget the saved pixels instead of restoring them. Used when the
 * screen they were read from has been replaced: writing them back
 * would blit into a RastPort that no longer exists.
 */
static void spike_pf_discard(void)
{
    g_pf.drawn = 0;
    g_pf.strips = 0;
    spike_pf_free_buffers();
}

/*
 * The screen was replaced: the pixels we saved came from a RastPort
 * that no longer exists, so they are dropped rather than drawn back,
 * and the frame follows the accent onto the new screen.
 */
static void spike_screen_changed(int replaced)
{
    if (replaced) {
        spike_pf_discard();
        g_pf.scr = g_accent.scr;
    }
    g_pf.pen = g_accent.pen;
#ifdef ES_PREVIEW_XOR
    spike_pf_accent_bytes();
#endif
}

/*
 * The screen and the accent pen are taken once, at startup, and kept.
 * Asking for a pen in the middle of a drag is asking for trouble: if
 * ObtainBestPen fails there the fallback is FILLPEN, which on the OS4
 * theme is a grey almost identical to the Workbench background - the
 * frame would be drawn and be invisible, which is indistinguishable
 * from not being drawn at all.
 */
static int spike_pf_init(void)
{
    g_pf.scr = g_accent.scr;      /* the screen the accent was taken on */
    g_pf.pen = g_accent.pen;
#ifdef ES_PREVIEW_XOR
    spike_pf_accent_bytes();
#endif
    return g_pf.scr != NULL;
}

static void spike_pf_cleanup(void)
{
    spike_pf_hide();
    g_pf.scr = NULL;
}

static void spike_pf_show(struct Screen *dragscr, const ESRect *r)
{
    int i;
#ifdef ES_PREVIEW_XOR
    int trusted = 1;
#endif

    if (g_pf.drawn &&
        g_pf.rect.x == r->x && g_pf.rect.y == r->y &&
        g_pf.rect.w == r->w && g_pf.rect.h == r->h) {
        spike_pf_fill();       /* same frame: just repair it */
        return;
    }
    spike_pf_hide();

    if (g_pf.scr == NULL || dragscr != g_pf.scr) {
        /* Silent once, and on AROS that silence hid the whole story. */
        spike_log("edgesnap: frame: screen mismatch (drag on %p, frame "
                  "screen %p)\n", (void *)dragscr, (void *)g_pf.scr);
        return;
    }
    g_pf.rect = *r;
    spike_pf_strips(r, g_pf.strip, &g_pf.strips);
    spike_log("edgesnap: frame: %d,%d %dx%d pen %ld strips %d\n",
              r->x, r->y, r->w, r->h, (long)g_pf.pen, g_pf.strips);

#ifndef ES_PREVIEW_XOR
    for (i = 0; i < g_pf.strips; i++) {
        ULONG bytes = (ULONG)(g_pf.strip[i].w * g_pf.strip[i].h * ES_PF_BPP);

        g_pf.saved[i] = (UBYTE *)AllocVec(bytes, MEMF_ANY);
        if (g_pf.saved[i] == NULL) {
            continue;          /* that strip simply will not be restored */
        }
        ES_PF_READ(&g_pf.scr->RastPort, g_pf.strip[i].x, g_pf.strip[i].y,
                   g_pf.saved[i], g_pf.strip[i].w * ES_PF_BPP,
                   g_pf.strip[i].w, g_pf.strip[i].h);
    }
    g_pf.drawn = 1;
    spike_pf_paint();
#else
    spike_pf_free_buffers();   /* a frame the handler took down left them */
    for (i = 0; i < g_pf.strips; i++) {
        ULONG bytes = (ULONG)(g_pf.strip[i].w * g_pf.strip[i].h * ES_PF_BPP);

        g_pf.saved[i] = (UBYTE *)AllocVec(bytes, MEMF_ANY);
        g_pf.mask[i] = (UBYTE *)AllocVec(bytes, MEMF_ANY);
        if (g_pf.saved[i] == NULL || g_pf.mask[i] == NULL) {
            if (g_pf.saved[i] != NULL) {
                FreeVec(g_pf.saved[i]);
                g_pf.saved[i] = NULL;
            }
            if (g_pf.mask[i] != NULL) {
                FreeVec(g_pf.mask[i]);
                g_pf.mask[i] = NULL;
            }
        }
    }
    /*
     * The mask and the first pass in ONE forbidden stretch, all four
     * strips: a release arriving in the middle would find the frame
     * either not yet up or fully up, never half of it. The reads are
     * checked: a driver that returns nothing would leave the mask made
     * of whatever the allocation held, and the second pass would then
     * paint that garbage, black on a fresh system. Such a frame falls
     * back to the plain inversion, which reads nothing. The probe
     * above all of it: a driver whose reads do not round-trip never
     * gets the accent written over pixels it cannot give back.
     */
    if (!g_pf.shallow) {
        trusted = spike_pf_reads_trusted(&g_pf.strip[0]);
    }
    Forbid();
    g_pf.plain = g_pf.shallow || !trusted;
    for (i = 0; i < g_pf.strips && !g_pf.plain; i++) {
        const ESRect *st = &g_pf.strip[i];
        UBYTE *p = g_pf.saved[i];
        ULONG n = (ULONG)(st->w * st->h * ES_PF_BPP), k;

        if (p == NULL || g_pf.mask[i] == NULL) {
            g_pf.plain = 1;    /* no memory: the inversion needs none */
            break;
        }
        if (ES_PF_READ(&g_pf.scr->RastPort, st->x, st->y, p,
                       st->w * ES_PF_BPP, st->w, st->h) <
            (ULONG)(st->w * st->h)) {
            g_pf.plain = 1;
            break;
        }
        for (k = 0; k < n; k++) {
            g_pf.mask[i][k] = p[k] ^ g_pf.accent[k & 3];
        }
    }
    if (!g_pf.plain) {
        int agreed = 1;

        for (i = 0; i < g_pf.strips; i++) {
            const ESRect *st = &g_pf.strip[i];
            UBYTE *p = g_pf.saved[i];
            ULONG n = (ULONG)(st->w * st->h * ES_PF_BPP), k;

            for (k = 0; k < n; k++) {
                p[k] ^= g_pf.mask[i][k];   /* which is the accent */
            }
            ES_PF_WRITE(p, st->w * ES_PF_BPP, &g_pf.scr->RastPort,
                        st->x, st->y, st->w, st->h);
        }
        /*
         * Read the strips back and compare them with the accent. A
         * driver whose reads count pixels but return zeros, or a
         * format that loses bits on the way, would make the second
         * pass paint garbage; caught here, the accent is taken off
         * again and the frame becomes the plain inversion instead.
         */
        for (i = 0; i < g_pf.strips && agreed; i++) {
            const ESRect *st = &g_pf.strip[i];
            UBYTE *p = g_pf.saved[i];
            ULONG n = (ULONG)(st->w * st->h * ES_PF_BPP), k;

            ES_PF_READ(&g_pf.scr->RastPort, st->x, st->y, p,
                       st->w * ES_PF_BPP, st->w, st->h);
            for (k = 0; k < n; k++) {
                if ((k & 3) != 0 && p[k] != g_pf.accent[k & 3]) {
                    agreed = 0;   /* alpha is not compared */
                    break;
                }
            }
        }
        if (!agreed) {
            for (i = 0; i < g_pf.strips; i++) {
                const ESRect *st = &g_pf.strip[i];
                UBYTE *p = g_pf.saved[i];
                ULONG n = (ULONG)(st->w * st->h * ES_PF_BPP), k;

                for (k = 0; k < n; k++) {
                    p[k] = g_pf.mask[i][k] ^ g_pf.accent[k & 3];
                }
                ES_PF_WRITE(p, st->w * ES_PF_BPP, &g_pf.scr->RastPort,
                            st->x, st->y, st->w, st->h);
            }
            g_pf.plain = 1;
            /*
             * And never again on this screen. Without this the next
             * drag tried the masked frame once more, wrote the accent
             * over pixels it could not give back, and left another
             * trace: the tester saw one per drag, not one in total.
             */
            g_pf.trust = 0;
        }
    }
    if (g_pf.plain) {
        spike_pf_invert();
    }
    g_pf.drawn = 1;
    Permit();
    if (g_pf.plain && !g_pf.said_plain) {
        g_pf.said_plain = 1;
        spike_log("edgesnap: frame: %s, drawn as a plain inversion\n",
                  g_pf.shallow ? "screen below 24 bits"
                               : "pixel reads not trusted");
    }
#endif
}
#endif /* ES_PREVIEW_PIXELS */

#ifdef ES_PREVIEW_WINDOWS
/* MorphOS draws its preview with borderless windows, which Intuition
 * disposes of with the screen, so there is nothing of ours to drop. */
static void spike_screen_changed(int replaced)
{
    (void)replaced;
}
#endif

static int spike_is_preview_win(struct Window *w)
{
    int i;

    for (i = 0; i < 4; i++) {
        if (g_preview.bars[i] == w) {
            return 1;
        }
    }
    return 0;
}

/*
 * Repair the frame. Something painting over it - the window being
 * dragged, a refresh underneath - takes pieces out of it, and a solid
 * fill can simply be repeated. Called on every engine step while a
 * drag is in flight, which is often enough that the eye never catches
 * the gap. On MorphOS the frame is made of real windows and looks
 * after itself.
 */
static void spike_preview_refresh(void)
{
#if defined(ES_PREVIEW_PIXELS) || defined(ES_PREVIEW_XOR)
    spike_pf_fill();
#endif
}

static void spike_preview_hide(void)
{
#if defined(ES_PREVIEW_PIXELS) || defined(ES_PREVIEW_XOR)
    spike_pf_hide();
#else
    int i;

    if (!g_preview.visible) {
        return;
    }
    for (i = 0; i < 4; i++) {
        if (g_preview.bars[i] != NULL) {
            CloseWindow(g_preview.bars[i]);
            g_preview.bars[i] = NULL;
        }
    }
    if (g_preview.pen_obtained) {
        ReleasePen(g_preview.pen_cm, (ULONG)g_preview.pen);
        g_preview.pen_obtained = 0;
    }
    g_preview.visible = 0;
    spike_publish_ignored();
#endif
}

#ifdef ES_PREVIEW_WINDOWS
static struct Window *spike_preview_bar(struct Screen *scr, LONG pen,
                                        int x, int y, int w, int h)
{
    struct Window *win;

    win = OpenWindowTags(NULL,
                         WA_CustomScreen, scr,
                         WA_Left, x,
                         WA_Top, y,
                         WA_Width, w,
                         WA_Height, h,
                         WA_Flags, WFLG_BORDERLESS | WFLG_SMART_REFRESH |
                                   WFLG_NOCAREREFRESH,
                         WA_Activate, FALSE,
                         TAG_DONE);
    if (win != NULL) {
        SetAPen(win->RPort, (ULONG)pen);
        RectFill(win->RPort, 0, 0, win->Width - 1, win->Height - 1);
    }
    return win;
}
#endif /* ES_PREVIEW_WINDOWS */

static void spike_preview_show(struct Screen *dragscr, const ESRect *r)
{
#if defined(ES_PREVIEW_PIXELS) || defined(ES_PREVIEW_XOR)
    spike_pf_show(dragscr, r);
#else
    struct Screen *scr;
    struct DrawInfo *dri;
    LONG pen = 3;
    int t = ES_FRAME_PX;
    int i, ok;
    ESRect bar[4];
    int bars;

    if (g_preview.visible &&
        g_preview.rect.x == r->x && g_preview.rect.y == r->y &&
        g_preview.rect.w == r->w && g_preview.rect.h == r->h) {
        return;
    }
    spike_preview_hide();

    /*
     * Only the default public screen for now: LockPubScreen guarantees it
     * stays alive while the bars open; visitor windows keep it open after
     * the unlock. A drag on another screen just gets no preview.
     */
    scr = LockPubScreen(NULL);
    if (scr == NULL) {
        spike_log("edgesnap: preview: no default public screen\n");
        return;
    }
    if (scr != dragscr) {
        spike_log("edgesnap: preview: drag is not on the default public "
                  "screen, no preview\n");
        UnlockPubScreen(NULL, scr);
        return;
    }

    /*
     * Frame color: an explicit azure accent via ObtainBestPen - exact on
     * the 32-bit screens both OSes run. The old FILLPEN choice was
     * invisible on OS4: its theme resolves FILLPEN to a gray nearly
     * identical to the Workbench background (field finding 2026-08-26).
     */
    g_preview.pen_cm = scr->ViewPort.ColorMap;
    pen = ObtainBestPen(g_preview.pen_cm,
                        0x22222222UL, 0x88888888UL, 0xFFFFFFFFUL,
                        OBP_Precision, PRECISION_GUI,
                        TAG_DONE);
    if (pen != -1) {
        g_preview.pen_obtained = 1;
        g_preview.pen = pen;
    } else {
        pen = 3;
        dri = GetScreenDrawInfo(scr);
        if (dri != NULL) {
            if (dri->dri_NumPens > FILLPEN) {
                pen = dri->dri_Pens[FILLPEN];
            }
            FreeScreenDrawInfo(scr, dri);
        }
        spike_log("edgesnap: preview: ObtainBestPen failed, fallback "
                  "pen %ld\n", (long)pen);
    }

    if (r->w < 2 * t || r->h < 2 * t) {
        t = 1;
    }
    bar[0].x = r->x;
    bar[0].y = r->y;
    bar[0].w = r->w;
    bar[0].h = t;
    bar[1].x = r->x;
    bar[1].y = r->y + r->h - t;
    bar[1].w = r->w;
    bar[1].h = t;
    bar[2].x = r->x;
    bar[2].y = r->y + t;
    bar[2].w = t;
    bar[2].h = r->h - 2 * t;
    bar[3].x = r->x + r->w - t;
    bar[3].y = r->y + t;
    bar[3].w = t;
    bar[3].h = r->h - 2 * t;
    bars = (bar[2].h > 0) ? 4 : 2;

    ok = 1;
    for (i = 0; i < bars; i++) {
        g_preview.bars[i] = spike_preview_bar(scr, pen, bar[i].x, bar[i].y,
                                              bar[i].w, bar[i].h);
        if (g_preview.bars[i] == NULL) {
            ok = 0;
        }
    }
    g_preview.visible = 1; /* set before a possible hide on failure */
    g_preview.rect = *r;
    UnlockPubScreen(NULL, scr);
    spike_publish_ignored();
    if (!ok) {
        spike_log("edgesnap: preview: OpenWindow failed, no frame\n");
        spike_preview_hide();
    }
#endif
}

/* ----------------------------------------------------- the divider */

/*
 * The handle the user grabs to re-balance two snapped windows. It is a
 * thin window of ours sitting on the seam: it gets its own IDCMP, so
 * nothing is stolen from anyone, and the resizing itself is the
 * library's job - we only report where the pointer went.
 */

/*
 * The double arrow that says "this edge can be dragged", drawn by us.
 *
 * Not WA_PointerType: the system's built-in resize pointers are a
 * V53.37 feature, and on the AmigaOS 4.1 FE test machine asking for
 * one leaves the pointer BLANK - POINTERTYPE_BUSY included, so it is
 * not a missing image but the whole tag. A sprite of our own works on
 * every version of both systems and ignores the user's pointer theme.
 *
 * Intuition shows the ACTIVE window's pointer, so this can only appear
 * once the strip has been clicked - which is exactly when it is wanted.
 */

/*
 * The double arrow, under the name each system gives it: AmigaOS 4
 * points to the compass, MorphOS to the axis.
 */
#if defined(__amigaos4__)
#define ES_PTR_SEAM_VERTICAL   POINTERTYPE_EASTWESTRESIZE
#define ES_PTR_SEAM_HORIZONTAL POINTERTYPE_NORTHSOUTHRESIZE
#elif defined(__AROS__)
/* AROS has no system pointer types to ask for (its pointerclass.h
 * defines none). The strip lighting up under the pointer is the
 * affordance anyway; a double arrow of our own is later work. */
#define ES_PTR_SEAM_NONE 1
#else
#define ES_PTR_SEAM_VERTICAL   POINTERTYPE_HORIZONTALRESIZE
#define ES_PTR_SEAM_HORIZONTAL POINTERTYPE_VERTICALRESIZE
#endif

static struct Window *g_divider;
static int g_divider_vertical;
/* Which seam the strip is on. A layout can hold several - one window
 * facing two stacked ones has a vertical seam moving all three and a
 * horizontal one moving only the two - so the library is told which by
 * the line it sits on. */
static int g_divider_line;
static int g_divider_dragging;
static struct Screen *g_divider_scr;   /* blind drag: where the pointer is read */
/* Is the strip painted right now? It opens invisible and lights up when
 * the pointer comes to it. */
static int g_divider_hot;
/*
 * Where the drag starts on the seam, along the axis the seam moves on,
 * and whether the pointer has left that coordinate since. On AmigaOS 4
 * and MorphOS that is the press itself, read from its message. On AROS
 * it is the press too: the input handler, as it swallows the press,
 * keeps where the pointer stood on the seam's screen, and the task
 * takes that with the grab, however late it comes to it, so a drag
 * whose pointer has come to rest by then is still a drag. A press and
 * release that never leaves it is a click, not a drag, and moves
 * nothing: from 2.24 a seam's position may lie outside the limits it
 * can be dragged to (a window whose size limits kept it from filling
 * its cell), and a move asked for there would be clamped and would
 * shift the windows under a click.
 */
static int g_divider_press;
static int g_divider_moved;

/*
 * Is scr the front screen? From 2.24 the library's divider calls look
 * at the front screen only, while we read the pointer from the default
 * public screen. When that one is not in front, a pointer position
 * would be taken as one on another screen, so we behave as if there
 * were no seam: no handle, no line, no move. Read under LockIBase like
 * every other piece of Intuition state here; scr is only compared,
 * never followed.
 */
static int spike_divider_front(const struct Screen *scr)
{
    ULONG ilock;
    int front;

    if (scr == NULL) {
        return 0;
    }
    ilock = LockIBase(0);
    front = (ES_IBASE->FirstScreen == scr);
    UnlockIBase(ilock);
    return front;
}

static void spike_divider_close(void)
{
#ifdef ES_SEAM_NO_WINDOW
    spike_sl_hide();
#endif
    if (g_divider != NULL) {
        CloseWindow(g_divider);
        g_divider = NULL;
        g_divider_dragging = 0;
        spike_publish_ignored();
    }
}

#ifndef ES_SEAM_NO_WINDOW
/*
 * The seam the handle stands on, as the last sync found it (present is
 * 0 when it found none). Its limits clamp a drag: the position sent and
 * the one kept as the seam's name stay within them, so a pointer that
 * runs on past a limit cannot come to name a neighbouring seam. Its
 * windows take the focus when a drag ends.
 */
static struct ESnapDivider g_divider_seam;

/*
 * The seam is visible, and it has to be.
 *
 * It was invisible first, on the macOS reasoning that two tiled windows
 * should simply touch. But Intuition shows the pointer of the ACTIVE
 * window, not of the one under the mouse, so the double arrow only
 * appears once the strip has been grabbed - which leaves nothing at all
 * to tell anyone the seam is there or where it is. Reported from the
 * field as, exactly, "I cannot grab it".
 *
 * So it is drawn, in the same accent colour as the preview frame, and
 * it is ten pixels wide: a line you can see and a target you can hit.
 *
 * But drawn ONLY when it is wanted. A permanent bar across the screen
 * reads as damage rather than as a control, so the strip opens with
 * LAYERS_NOBACKFILL and paints nothing: what shows is the two window
 * edges that were there anyway. It lights up when the pointer comes
 * within ES_SEAM_SHOW_PX of it, which is the feedback Intuition will
 * not give us - it shows the ACTIVE window's pointer, so our double
 * arrow cannot appear on hover, only once the strip has been clicked.
 * Going out again is done by closing and reopening the strip: that
 * damages the area and the windows underneath repaint it, which is the
 * same trick used when the seam moves.
 */
static void spike_divider_paint(void)
{
    if (g_divider == NULL || g_accent.scr == NULL) {
        return;
    }
    SetAPen(g_divider->RPort, (ULONG)g_accent.pen);
    RectFill(g_divider->RPort, 0, 0, g_divider->Width - 1,
             g_divider->Height - 1);
}
/*
 * Grabbing the seam has to activate our strip, or Intuition stops
 * sending us mouse movements the moment the pointer leaves its eight
 * pixels. But an invisible window holding the keyboard is a trap: the
 * user drags the seam, types, and nothing happens anywhere.
 *
 * So the focus is handed on when the drag ends - to one of the two
 * windows just resized, whichever the pointer is on. Remembering who
 * had it before does not work: Intuition activates the window under
 * the pointer BEFORE delivering the click, so by the time we hear
 * about the press the answer is already "us", and sampling earlier
 * races the activation of whatever the user clicked last. Handing it
 * to the window under the pointer needs no history and cannot be
 * stale: the library validated both windows a moment ago, in the sync
 * that follows the release. The seam is the one that sync kept, the one
 * at the pointer, which is the one just dragged; not the first seam of
 * the layout. And the pointer is compared with the seam's position, not
 * with the edge of its strip.
 */
static void spike_divider_pass_focus(void)
{
    const struct ESnapDivider *d = &g_divider_seam;
    struct Window *win;

    if (!d->present || g_divider == NULL) {
        return;
    }
    if (d->vertical) {
        win = ((LONG)g_divider->WScreen->MouseX < d->position) ?
            d->windowA : d->windowB;
    } else {
        win = ((LONG)g_divider->WScreen->MouseY < d->position) ?
            d->windowA : d->windowB;
    }
    if (win != NULL) {
        ActivateWindow(win);
    }
}

static void spike_divider_park(void)
{
    struct Screen *scr;

    if (g_divider == NULL) {
        return;
    }
    scr = g_divider->WScreen;
    ChangeWindowBox(g_divider, (int)scr->MouseX - 4, (int)scr->MouseY - 4,
                    8, 8);
}

static void spike_divider_pointer(void)
{
    if (g_divider == NULL) {
        return;
    }
#ifndef ES_PTR_SEAM_NONE
    SetWindowPointer(g_divider,
                     WA_PointerType, g_divider_vertical ?
                         ES_PTR_SEAM_VERTICAL : ES_PTR_SEAM_HORIZONTAL,
                     TAG_DONE);
#endif
}

/*
 * Distance from the pointer to the strip, 0 when it is inside it. The
 * strip is a thin rectangle, so this is the usual box distance with the
 * two axes taken separately.
 */
static int spike_divider_distance(void)
{
    struct Screen *scr;
    int px, py, dx = 0, dy = 0;

    if (g_divider == NULL) {
        return 0x7FFF;
    }
    scr = g_divider->WScreen;
    px = (int)scr->MouseX;
    py = (int)scr->MouseY;
    if (px < g_divider->LeftEdge) {
        dx = g_divider->LeftEdge - px;
    } else if (px >= g_divider->LeftEdge + g_divider->Width) {
        dx = px - (g_divider->LeftEdge + g_divider->Width - 1);
    }
    if (py < g_divider->TopEdge) {
        dy = g_divider->TopEdge - py;
    } else if (py >= g_divider->TopEdge + g_divider->Height) {
        dy = py - (g_divider->TopEdge + g_divider->Height - 1);
    }
    return dx > dy ? dx : dy;
}

static void spike_divider_sync(void);

/*
 * Light the seam up when the pointer arrives, put it out when it
 * leaves. Called on pointer movement while nothing is being dragged.
 */
static void spike_divider_hover(void)
{
    static ULONG moves_since_ask;
    int d;

    if (g_divider_dragging) {
        return;
    }
    if (g_divider != NULL && !spike_divider_front(g_divider->WScreen)) {
        /* Another screen has come to the front: no seam here until the
         * sync finds ours in front again. */
        g_divider_seam.present = 0;
        spike_divider_close();
        return;
    }
    if (g_divider == NULL) {
        /*
         * No handle: a seam that was covered where the pointer stood
         * when the library was last asked, or a pair that has only
         * just formed. Ask again every few moves, as the AROS line
         * does, or the handle stays away until the next snap.
         */
        if (++moves_since_ask >= 6) {
            moves_since_ask = 0;
            spike_divider_sync();
        }
        return;
    }
    d = spike_divider_distance();
    if (!g_divider_hot && d <= ES_SEAM_SHOW_PX) {
        /*
         * Ask the library here, before lighting: the pointer may be on
         * a stretch of the seam that another window covers. The handle
         * lies behind that window now, so nothing would show over it,
         * but it would still light up above and below it, answering a
         * pointer that is not on the seam at all.
         */
        struct Screen *ps = LockPubScreen(NULL);
        struct ESnapDivider q;
        LONG px = 0, py = 0;
        int front = 0;

        if (ps != NULL) {
            px = (LONG)ps->MouseX;
            py = (LONG)ps->MouseY;
            front = spike_divider_front(ps);
            UnlockPubScreen(NULL, ps);
        }
        if (!front ||
            ES_CALL(ESnap_QueryDividerAt)(ES_DIVIDER_PX, px, py, &q) !=
                ES_OK || !q.present) {
            return;
        }
        /*
         * The answer may name another seam, one that lies nearer the
         * pointer than the handle's own (a corner where two meet). From
         * 2.24 a move on the handle's line goes to the seam the library
         * last named to us, so lighting the handle now would let the
         * drag resize a pair nobody grabbed. The handle goes to that
         * seam instead, and lights up there on the next move. Two
         * seams can share a line, never a strip, so the strip is
         * compared as well.
         */
        if (q.vertical != g_divider_seam.vertical ||
            q.position != g_divider_seam.position ||
            q.strip.x != g_divider_seam.strip.x ||
            q.strip.y != g_divider_seam.strip.y ||
            q.strip.w != g_divider_seam.strip.w ||
            q.strip.h != g_divider_seam.strip.h) {
            spike_divider_close();
            spike_divider_sync();
            return;
        }
        spike_divider_paint();
        g_divider_hot = 1;
        return;
    }
    if (g_divider_hot && d >= ES_SEAM_HIDE_PX) {
        /* Reopening is what erases it: closing damages the area and the
         * two windows underneath draw themselves back. */
        spike_divider_close();
        spike_divider_sync();
    }
}

/*
 * The handle's depth: directly in front of the higher of the pair's
 * two windows, NOT in front of everything. A window laid over the
 * pair then stays over the handle as well, so the layers clip the
 * handle's paint and a click there reaches that window. With
 * WindowToFront the invisible strip sat on top of every window, lit
 * up over one that covered the pair and took its clicks, resizing the
 * windows below (first real MorphOS machine, 2026-09-23).
 *
 * And only when the handle is not there already. MoveWindowInFrontOf()
 * is carried out later by Intuition, and it names a window that is not
 * ours: one closed in the meantime leaves Intuition working on freed
 * memory. That froze AmigaOS 4 whenever a window of the pair was closed
 * with its close gadget, which sits beside the seam (2026-11-09, a user
 * and the VM): the release of that click re-synced the handle and asked
 * for its depth again just as the window was going. The two windows
 * are looked up on their screen under LockIBase, as everywhere else,
 * so a window that has gone is never named at all.
 */
static int spike_window_on(struct Screen *scr, struct Window *win)
{
    struct Window *w;

    for (w = scr->FirstWindow; w != NULL; w = w->NextWindow) {
        if (w == win) {
            return w->WLayer != NULL;
        }
    }
    return 0;
}

static void spike_divider_depth(const struct ESnapDivider *d)
{
    struct Window *a = d->windowA, *b = d->windowB, *front = NULL;
    struct Screen *scr;
    struct Layer *l;
    ULONG ilock;
    int raise = 0;

    if (g_divider == NULL) {
        return;
    }
    scr = g_divider->WScreen;
    ilock = LockIBase(0);
    if (a != NULL && !spike_window_on(scr, a)) {
        a = NULL;
    }
    if (b != NULL && !spike_window_on(scr, b)) {
        b = NULL;
    }
    front = a != NULL ? a : b;
    if (a != NULL && b != NULL) {
        for (l = a->WLayer->front; l != NULL; l = l->front) {
            if (l == b->WLayer) {
                front = b;              /* B lies in front of A */
                break;
            }
        }
    }
    if (front != NULL) {
        /* already directly in front of it: nothing to ask for */
        raise = g_divider->WLayer == NULL ||
                g_divider->WLayer->back != front->WLayer;
    }
    UnlockIBase(ilock);
    if (raise) {
        MoveWindowInFrontOf(g_divider, front);
    }
}

/* Ask the library where the seam is and put the handle there. */
static void spike_divider_sync(void)
{
    struct ESnapDivider d;
    struct Screen *scr;

    {
        /*
         * The seam NEAREST THE POINTER, not the first one in the
         * layout: with several seams on screen the one the user means
         * is the one they are reaching for.
         */
        struct Screen *ps = LockPubScreen(NULL);
        LONG px = 0, py = 0;
        LONG rc = ES_ERR_UNSUPPORTED;
        int front = 0;

        if (ps != NULL) {
            px = (LONG)ps->MouseX;
            py = (LONG)ps->MouseY;
            front = spike_divider_front(ps);
            UnlockPubScreen(NULL, ps);
        }
        if (front) {
            rc = ES_CALL(ESnap_QueryDividerAt)(ES_DIVIDER_PX, px, py, &d);
        }
        if (rc != ES_OK || !d.present) {
            g_divider_seam.present = 0;
            spike_divider_close();
            return;
        }
    }
    g_divider_seam = d;
    if (g_divider != NULL) {
        /*
         * Moving a painted window drags its paint across the screen,
         * so when the seam has actually moved the handle is closed and
         * a new one opened: closing damages the area and the windows
         * underneath repaint it themselves.
         */
        if (g_divider->LeftEdge != (int)d.strip.x ||
            g_divider->TopEdge != (int)d.strip.y ||
            g_divider->Width != (int)d.strip.w ||
            g_divider->Height != (int)d.strip.h) {
            spike_divider_close();
        }
    }
    if (g_divider != NULL) {
        spike_divider_depth(&d);
        g_divider_vertical = (int)d.vertical;
        g_divider_line = (int)d.position;   /* the seam just named to us */
        return;
    }

    scr = LockPubScreen(NULL);
    if (scr == NULL) {
        return;
    }
    /*
     * The handle draws NOTHING. macOS and Windows put no line between
     * two tiled windows - the seam is found by the pointer changing
     * shape over it, and a permanent bar across the screen reads as
     * damage, not as an affordance. LAYERS_NOBACKFILL stops Intuition
     * clearing the strip, so what shows through is the two window
     * edges that are already there.
     */
    g_divider = OpenWindowTags(NULL,
                               WA_CustomScreen, scr,
                               WA_Left, (int)d.strip.x,
                               WA_Top, (int)d.strip.y,
                               WA_Width, (int)d.strip.w,
                               WA_Height, (int)d.strip.h,
                               /*
                                * SIMPLE_REFRESH, not SMART: a smart
                                * window owns a bitmap, and NOBACKFILL
                                * would leave that bitmap uncleared,
                                * which is garbage rather than
                                * transparency. A simple layer with no
                                * backfill leaves the screen pixels
                                * alone, so an unpainted strip shows the
                                * two window edges that were already
                                * there.
                                */
                               /*
                                * NOT NOCAREREFRESH: the strip paints
                                * nothing, so whatever covers it and
                                * goes away leaves ITS pixels in our
                                * layer, and with the refresh ignored
                                * they stayed there for as long as the
                                * pair existed (seen on AmigaOS 4 and
                                * MorphOS, and on real MorphOS hardware,
                                * 2026-09-07). Hearing the damage is
                                * what lets us hand it back, below.
                                */
                               WA_Flags, WFLG_BORDERLESS |
                                         WFLG_SIMPLE_REFRESH |
                                         WFLG_REPORTMOUSE | WFLG_RMBTRAP,
                               WA_IDCMP, IDCMP_MOUSEBUTTONS |
                                         IDCMP_MOUSEMOVE |
                                         IDCMP_REFRESHWINDOW,
                               WA_Activate, FALSE,
                               WA_BackFill, LAYERS_NOBACKFILL,
                               TAG_DONE);
    UnlockPubScreen(NULL, scr);
    if (g_divider == NULL) {
        spike_log("edgesnap: divider window would not open\n");
        return;
    }
    spike_log("edgesnap: divider handle open\n");
    spike_divider_depth(&d);
    g_divider_vertical = d.vertical;
    g_divider_line = (int)d.position;
    g_divider_hot = 0;          /* opens invisible: see the note above */
    spike_divider_pointer();
    spike_publish_ignored();
}

/*
 * One IDCMP round for the handle.
 *
 * The port is taken ONCE, before the loop, and the loop stops the
 * moment the handle is no longer the same window. Everything in here
 * can close it - a release re-asks where the seam is and there may no
 * longer be one, a failed move closes it outright - and re-reading
 * g_divider->UserPort after that is a read through a freed pointer.
 * Messages left on the old port belong to a window that has gone; the
 * new one, if any, is waited on in the next round.
 */
static void spike_apply_report(const struct ESnapReport *r);

static void spike_divider_events(void)
{
    struct IntuiMessage *im;
    struct MsgPort *port;

    if (g_divider == NULL) {
        return;
    }
    port = g_divider->UserPort;
    while ((im = (struct IntuiMessage *)GetMsg(port)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        LONG mx = (LONG)im->MouseX, my = (LONG)im->MouseY;
        ReplyMsg((struct Message *)im);

        if (cls == IDCMP_REFRESHWINDOW) {
            /*
             * Something covered the strip and went away. The damage is
             * ours and we have nothing to paint with: the pixels under
             * a transparent window belong to the windows below. So
             * acknowledge the damage, then close the handle and open a
             * new one - closing hands the area back, and they repaint
             * it themselves. Never during a drag: closing a window
             * under a held button is how AROS was frozen once, and the
             * drag needs the handle it is holding.
             */
            BeginRefresh(g_divider);
            EndRefresh(g_divider, TRUE);
            if (!g_divider_dragging) {
                spike_divider_close();
                spike_divider_sync();
                return;
            }
            continue;
        }
        if (cls == IDCMP_MOUSEBUTTONS) {
            if (code == SELECTDOWN) {
#ifdef ES_SEAM_DRAG_BLIND
                {
                    struct ESnapReport rep;

                    g_divider_scr = g_divider->WScreen;
                    g_divider_dragging = 1;
                    /*
                     * The engine saw this press as any other, and the
                     * active window is one of the two we are about to
                     * resize: "the window moved while the pointer
                     * moved" would read as a drag of it. Told to forget
                     * the press, it sits this one out.
                     */
                    ES_CALL(ESnap_ResetInput)(&rep);
                    spike_apply_report(&rep);
                }
#else
                g_divider_dragging = 1;
                /*
                 * Where the button went down, from the message itself:
                 * the handle has not moved yet, so its window-relative
                 * reading is exact, and a pointer that has gone on since
                 * then is already a drag.
                 */
                g_divider_press = (int)(g_divider_vertical ?
                                        g_divider->LeftEdge + mx :
                                        g_divider->TopEdge + my);
                g_divider_moved = 0;
                /* active window: otherwise the moves stop at our edge */
                ActivateWindow(g_divider);
                spike_divider_pointer();
                /*
                 * Shrink to a speck under the pointer for the duration
                 * of the drag. A full-height strip is invisible only as
                 * long as nothing renders it - and with window
                 * transparency switched on, the compositor renders it,
                 * so a band that lags behind the seam (the windows are
                 * placed asynchronously) or stops at the clamp shows up
                 * as a stray vertical line. Eight pixels under the
                 * pointer cannot be seen, and the window stays active,
                 * which is what keeps the double arrow and the mouse
                 * reports coming.
                 */
                spike_divider_park();
#endif
            } else if (code == SELECTUP) {
                g_divider_dragging = 0;
                /*
                 * Re-ask where the seam is now: the drag moved it, and
                 * it may have stopped existing altogether. The wait is
                 * the same one the snap path needs - ChangeWindowBox()
                 * returns before the windows have moved, and asking too
                 * early finds a pair whose geometry does not match yet,
                 * which reads as "no seam" and takes the handle away.
                 * The focus then goes by the seam that sync kept.
                 */
                Delay(10L);
                spike_divider_sync();
                spike_divider_pass_focus();
                spike_log_flush();
            }
            if (g_divider == NULL || g_divider->UserPort != port) {
                return;
            }
        } else if (cls == IDCMP_MOUSEMOVE && g_divider_dragging) {
#ifdef ES_SEAM_DRAG_BLIND
            continue;              /* followed through the counters */
#endif
            /*
             * Take the pointer from the SCREEN, not from the message's
             * window-relative coordinates: we move this very window to
             * follow the seam, so a relative reading would be measured
             * against a position that has already changed under it.
             */
            LONG pos = g_divider_vertical ?
                (LONG)g_divider->WScreen->MouseX :
                (LONG)g_divider->WScreen->MouseY;
            LONG rc = ES_OK;

            if (!spike_divider_front(g_divider->WScreen)) {
                continue;          /* another screen in front: no seam */
            }
            if (pos != (LONG)g_divider_press) {
                g_divider_moved = 1;
            }
            /*
             * The drag goes from the clamped value: past a limit the
             * windows stop, and so does the position we send and keep.
             */
            if (pos < g_divider_seam.minPosition) {
                pos = g_divider_seam.minPosition;
            }
            if (pos > g_divider_seam.maxPosition) {
                pos = g_divider_seam.maxPosition;
            }
            if (g_divider_moved && pos != (LONG)g_divider_line) {
                rc = ES_CALL(ESnap_MoveDividerAt)((LONG)g_divider_vertical,
                                                  (LONG)g_divider_line,
                                                  pos);
                if (rc == ES_OK) {
                    /*
                     * The seam has moved, so its NAME has changed with
                     * it: keep the line up to date or the next call
                     * would be asking for a seam that is no longer
                     * where it was, and the drag would die a few pixels
                     * in. The clamped value, never the raw pointer: a
                     * library before 2.24 takes the seam nearest the
                     * line, and a pointer that ran on past the limit
                     * towards the next seam would name that one.
                     */
                    g_divider_line = (int)pos;
                }
            }
            if (rc == ES_OK) {
                /*
                 * Follow the POINTER, not the seam. Asking the library
                 * where the seam is now would race the placement it
                 * has just asked for - ChangeWindowBox() returns before
                 * the window has moved - and the answer would be stale
                 * exactly when the drag is fast. The seam is re-read
                 * once, on release, when everything has settled.
                 */
                spike_divider_park();
            } else {
                spike_log("edgesnap: divider gone (%ld)\n", (long)rc);
                g_divider_dragging = 0;
                spike_divider_close();
                return;
            }
        }
    }
}

#else /* ES_SEAM_NO_WINDOW */

/* ------------------------------------ the seam as a line on the screen */

/*
 * One strip in the accent colour over the seam, drawn and taken away
 * with the frame's masked XOR (see spike_pf_show): what is there XOR the
 * accent, twice. Task context only, under Forbid like the frame.
 */
static struct {
    int shown;
    int plain;                 /* drawn as a plain inversion */
    ESRect rect;
    UBYTE *saved;
    UBYTE *mask;
} g_sl;

static void spike_sl_invert(void)
{
    struct RastPort rp;

    rp = g_pf.scr->RastPort;
    SetDrMd(&rp, COMPLEMENT);
    RectFill(&rp, g_sl.rect.x, g_sl.rect.y,
             g_sl.rect.x + g_sl.rect.w - 1, g_sl.rect.y + g_sl.rect.h - 1);
}

static void spike_sl_show(const ESRect *r)
{
    ULONG bytes, n, k;
    int ok = 0;
    int trusted = 1;

    if (g_sl.shown || g_pf.scr == NULL || r->w <= 0 || r->h <= 0) {
        return;
    }
    g_sl.rect = *r;
    bytes = (ULONG)(r->w * r->h * ES_PF_BPP);
    g_sl.saved = (UBYTE *)AllocVec(bytes, MEMF_ANY);
    g_sl.mask = (UBYTE *)AllocVec(bytes, MEMF_ANY);
    if (!g_pf.shallow) {
        trusted = spike_pf_reads_trusted(r);   /* same probe as the frame */
    }
    Forbid();
    g_sl.plain = g_pf.shallow || !trusted ||
                 g_sl.saved == NULL || g_sl.mask == NULL;
    if (!g_sl.plain) {
        n = bytes;
        if (ES_PF_READ(&g_pf.scr->RastPort, r->x, r->y, g_sl.saved,
                       r->w * ES_PF_BPP, r->w, r->h) >= (ULONG)(r->w * r->h)) {
            for (k = 0; k < n; k++) {
                g_sl.mask[k] = g_sl.saved[k] ^ g_pf.accent[k & 3];
                g_sl.saved[k] ^= g_sl.mask[k];        /* the accent */
            }
            ES_PF_WRITE(g_sl.saved, r->w * ES_PF_BPP, &g_pf.scr->RastPort,
                        r->x, r->y, r->w, r->h);
            ok = 1;
            ES_PF_READ(&g_pf.scr->RastPort, r->x, r->y, g_sl.saved,
                       r->w * ES_PF_BPP, r->w, r->h);
            for (k = 0; k < n; k++) {
                if ((k & 3) != 0 && g_sl.saved[k] != g_pf.accent[k & 3]) {
                    ok = 0;
                    break;
                }
            }
            if (!ok) {              /* take the accent off again */
                for (k = 0; k < n; k++) {
                    g_sl.saved[k] = g_sl.mask[k] ^ g_pf.accent[k & 3];
                }
                ES_PF_WRITE(g_sl.saved, r->w * ES_PF_BPP,
                            &g_pf.scr->RastPort, r->x, r->y, r->w, r->h);
            }
        }
        if (!ok) {
            g_sl.plain = 1;
        }
    }
    if (g_sl.plain) {
        spike_sl_invert();
    }
    g_sl.shown = 1;
    Permit();
}

static void spike_sl_hide(void)
{
    if (g_sl.shown && g_pf.scr != NULL) {
        Forbid();
        if (g_sl.plain) {
            /* With no trustworthy readback there is no original pixel to
             * compare against. The second inversion is the only possible
             * erase, and it cannot be made safe against repainting below. */
            spike_sl_invert();
        } else {
            const ESRect *r = &g_sl.rect;
            ULONG n = (ULONG)(r->w * r->h * ES_PF_BPP), k, j;

            ES_PF_READ(&g_pf.scr->RastPort, r->x, r->y, g_sl.saved,
                       r->w * ES_PF_BPP, r->w, r->h);
            for (k = 0; k < n; k += ES_PF_BPP) {
                /* Restore only a pixel that is still our accent. If the
                 * window below repainted it, that new pixel belongs to the
                 * window and must be left alone. Byte zero is padding/alpha
                 * on this path, so it does not participate in the test. */
                if (g_sl.saved[k + 1] == g_pf.accent[1] &&
                    g_sl.saved[k + 2] == g_pf.accent[2] &&
                    g_sl.saved[k + 3] == g_pf.accent[3]) {
                    for (j = 0; j < ES_PF_BPP; j++) {
                        g_sl.saved[k + j] =
                            g_sl.mask[k + j] ^ g_pf.accent[j];
                    }
                }
            }
            ES_PF_WRITE(g_sl.saved, r->w * ES_PF_BPP, &g_pf.scr->RastPort,
                        r->x, r->y, r->w, r->h);
        }
        g_sl.shown = 0;
        Permit();
    }
    if (g_sl.saved != NULL) {
        FreeVec(g_sl.saved);
        g_sl.saved = NULL;
    }
    if (g_sl.mask != NULL) {
        FreeVec(g_sl.mask);
        g_sl.mask = NULL;
    }
    g_sl.shown = 0;
}

/* ------------------------------------------- the seam, without window */

static struct {
    int present;
    int vertical;
    int line;
    int hot;                   /* the line is lit, the pointer on it */
    int min_pos, max_pos;      /* how far the seam may go            */
    int track;                 /* during a drag: where the line is   */
    ESRect strip;
    struct Screen *scr;
    struct Window *wa, *wb;    /* its first windows, for the focus   */
} g_seam;

/* Is this seam open at (x, y), a point on its strip? */
static int spike_seam_open_at(int x, int y)
{
    struct ESnapDivider d;

    return ES_CALL(ESnap_QueryDividerAt)(ES_DIVIDER_PX, (LONG)x, (LONG)y,
                                         &d) == ES_OK &&
           d.present && (int)d.position == g_seam.line &&
           (int)d.vertical == g_seam.vertical;
}

/*
 * The stretch of the seam the line may be drawn on: the run around the
 * pointer that no other window covers. The line goes straight onto the
 * screen, past every layer, so drawn along the whole strip it crossed
 * a window laid over part of the pair (2026-09-24). What is covered is
 * the library's to say, one point at a time, because it knows every
 * window on the seam; eight pixels a step, asked once per lighting.
 */
static void spike_seam_visible_run(ESRect *out)
{
    const ESRect *s = &g_seam.strip;
    int along0, along1, at, lo, hi, cross;

    *out = *s;
    if (g_seam.scr == NULL) {
        return;
    }
    if (g_seam.vertical) {
        along0 = s->y;
        along1 = s->y + s->h - 1;
        at = (int)g_seam.scr->MouseY;
        cross = s->x + s->w / 2;
    } else {
        along0 = s->x;
        along1 = s->x + s->w - 1;
        at = (int)g_seam.scr->MouseX;
        cross = s->y + s->h / 2;
    }
    if (at < along0) {
        at = along0;
    } else if (at > along1) {
        at = along1;
    }
#define ES_SEAM_OPEN(a) (g_seam.vertical ? spike_seam_open_at(cross, (a)) \
                                         : spike_seam_open_at((a), cross))
    lo = at;
    while (lo - 8 >= along0 && ES_SEAM_OPEN(lo - 8)) {
        lo -= 8;
    }
    if (lo - 8 < along0 && lo != along0 && ES_SEAM_OPEN(along0)) {
        lo = along0;
    }
    hi = at;
    while (hi + 8 <= along1 && ES_SEAM_OPEN(hi + 8)) {
        hi += 8;
    }
    if (hi + 8 > along1 && hi != along1 && ES_SEAM_OPEN(along1)) {
        hi = along1;
    }
#undef ES_SEAM_OPEN
    if (g_seam.vertical) {
        out->y = lo;
        out->h = hi - lo + 1;
    } else {
        out->x = lo;
        out->w = hi - lo + 1;
    }
}

static void spike_seam_light(int on)
{
    if (on && !g_seam.hot) {
        ESRect run;

        spike_seam_visible_run(&run);
        spike_sl_show(&run);
        g_seam.hot = 1;
        g_shared.seam_scr = g_seam.scr;    /* before the handler may look */
        g_shared.seam_left = run.x;
        g_shared.seam_top = run.y;
        g_shared.seam_right = run.x + run.w - 1;
        g_shared.seam_bottom = run.y + run.h - 1;
        g_shared.seam_hot = 1;
    } else if (!on && g_seam.hot) {
        g_shared.seam_hot = 0;
        g_seam.hot = 0;
        spike_sl_hide();
    }
}

static int spike_divider_distance(void)
{
    int px, py, dx = 0, dy = 0;
    const ESRect *r = &g_seam.strip;

    if (!g_seam.present || g_seam.scr == NULL) {
        return 0x7FFF;
    }
    px = (int)g_seam.scr->MouseX;
    py = (int)g_seam.scr->MouseY;
    if (px < r->x) {
        dx = r->x - px;
    } else if (px >= r->x + r->w) {
        dx = px - (r->x + r->w - 1);
    }
    if (py < r->y) {
        dy = r->y - py;
    } else if (py >= r->y + r->h) {
        dy = py - (r->y + r->h - 1);
    }
    return dx > dy ? dx : dy;
}

static void spike_seam_query(void);

/*
 * Light the seam up when the pointer arrives, put it out when it
 * leaves. While no seam is lit the library is asked again every few
 * moves where the nearest one is: a seam asked for right after a snap
 * finds windows that have not moved yet and answers "none", and the
 * one asked for on the last release is not the nearest once the
 * pointer has crossed the screen. Asking is a walk over a handful of
 * windows, and the pointer moving is the only time the answer can
 * change for us.
 */
static void spike_divider_hover(void)
{
    static ULONG moves_since_ask;
    int d;

    if (g_divider_dragging) {
        return;
    }
    if (g_seam.present && !spike_divider_front(g_seam.scr)) {
        /* Another screen has come to the front: no seam here until a
         * query finds ours in front again, as the windowed hover does.
         * A screen that comes forward under a pointer at rest is the
         * input handler's to notice (spike_cx_action). */
        spike_seam_light(0);
        g_seam.present = 0;
        return;
    }
    /* Lit, the answer is checked more often: the pointer may slide
     * along the seam onto a part another window covers. */
    if (++moves_since_ask >= (g_seam.hot ? 3u : 6u)) {
        moves_since_ask = 0;
        spike_seam_query();
    }
    if (!g_seam.present) {
        return;
    }
    d = spike_divider_distance();
    if (!g_seam.hot && d <= ES_SEAM_SHOW_PX) {
        /*
         * Ask once more, here, before lighting. The answer kept from
         * a few moves ago was given where the pointer was then, and
         * only the library can say whether another window lies on the
         * seam at this point: the line is drawn straight onto the
         * screen and would cross that window (2026-09-23).
         */
        spike_seam_query();
        if (g_seam.present &&
            spike_divider_distance() <= ES_SEAM_SHOW_PX) {
            spike_seam_light(1);
        }
    } else if (g_seam.hot && d >= ES_SEAM_HIDE_PX) {
        spike_seam_light(0);
    }
}

/* Ask the library where the seam nearest the pointer is, and remember it. */
static void spike_seam_query(void)
{
    struct ESnapDivider d;
    struct Screen *ps = LockPubScreen(NULL);
    LONG px = 0, py = 0, rc = ES_ERR_UNSUPPORTED;
    int front = 0;

    if (ps != NULL) {
        px = (LONG)ps->MouseX;
        py = (LONG)ps->MouseY;
        front = spike_divider_front(ps);
        UnlockPubScreen(NULL, ps);
    }
    if (front) {
        rc = ES_CALL(ESnap_QueryDividerAt)(ES_DIVIDER_PX, px, py, &d);
    }
    if (rc != ES_OK || !d.present) {
        spike_seam_light(0);
        g_seam.present = 0;
        return;
    }
    if (g_seam.hot &&
        (g_seam.strip.x != (int)d.strip.x || g_seam.strip.y != (int)d.strip.y ||
         g_seam.strip.w != (int)d.strip.w || g_seam.strip.h != (int)d.strip.h)) {
        spike_seam_light(0);        /* the line moves: off, then on again */
    }
    if (!g_seam.present || g_seam.line != (int)d.position ||
        g_seam.vertical != (int)d.vertical) {
        spike_log("edgesnap: seam at %ld (%s)\n", (long)d.position,
                  d.vertical ? "vertical" : "horizontal");
    }
    g_seam.present = 1;
    g_seam.vertical = (int)d.vertical;
    g_seam.line = (int)d.position;
    g_seam.min_pos = (int)d.minPosition;
    g_seam.max_pos = (int)d.maxPosition;
    g_seam.strip.x = (int)d.strip.x;
    g_seam.strip.y = (int)d.strip.y;
    g_seam.strip.w = (int)d.strip.w;
    g_seam.strip.h = (int)d.strip.h;
    g_seam.scr = g_accent.scr != NULL ? g_accent.scr : ps;
    g_seam.wa = d.windowA;
    g_seam.wb = d.windowB;
}

static void spike_divider_sync(void)
{
    spike_seam_query();
    spike_divider_hover();
}

/*
 * After a seam drag the focus goes to the window under the pointer: of
 * the seam the query after the release kept (the one at the pointer,
 * which is the one just dragged, its windows validated a moment ago),
 * the window on the pointer's side of its position.
 */
static void spike_divider_pass_focus(void)
{
    struct Window *win;

    if (!g_seam.present || g_seam.scr == NULL) {
        return;
    }
    if (g_seam.vertical) {
        win = ((int)g_seam.scr->MouseX < g_seam.line) ? g_seam.wa
                                                       : g_seam.wb;
    } else {
        win = ((int)g_seam.scr->MouseY < g_seam.line) ? g_seam.wa
                                                       : g_seam.wb;
    }
    if (win != NULL) {
        ActivateWindow(win);
    }
}

static void spike_divider_events(void)
{
    /* no handle window, so nothing ever arrives here */
}

#endif /* ES_SEAM_NO_WINDOW */

/* -------------------------------------------------- core glue (phase 2) */

static ULONG g_seen_presses;
static ULONG g_seen_releases;
static ULONG g_seen_moves;
#ifdef ES_SEAM_NO_WINDOW
static ULONG g_seen_grabs;
#endif

/*
 * The frontend contributes raw input facts and draws the frame; every
 * decision (drag detection, zones, snapping, restore) happens inside
 * the library body. A library must not print, so it reports what it
 * did and we log it here.
 */
static int g_drag_active;

#ifdef ES_PREVIEW_PIXELS
/*
 * Would the frame be carried off by the window being dragged? It is
 * painted into the screen's own pixels, and with "Drag window with
 * contents" (IControl's opaque move) and no compositing, AmigaOS 4
 * moves a window by copying its pixels on the screen, ours included:
 * the strips that lay on the window travel with it and stay there as
 * blue lines once the frame is gone (a Sam460 with a Radeon RX, and the
 * VM with compositing turned off, 2026-11-09). A frame of real windows
 * is no way out: windows opened during a drag only appear on release,
 * with or without compositing. So in that one combination the frame is
 * left out for the drag, and the snap works as ever. A composited
 * screen keeps each window's pixels apart, and a drag by outline moves
 * nothing until the release; both keep the frame.
 */
static int g_pf_carried;

static int spike_pf_opaque_move(void)
{
    static UBYTE buf[16384];
    static const char *const files[2] = {
        "ENV:Sys/gui.prefs", "ENV:Sys/icontrol.prefs"
    };
    int f;

    for (f = 0; f < 2; f++) {
        BPTR fh = Open((STRPTR)files[f], MODE_OLDFILE);
        LONG len, pos = 12;

        if (fh == 0) {
            continue;
        }
        len = Read(fh, buf, (LONG)sizeof(buf));
        Close(fh);
        while (pos + 8 <= len) {
            ULONG size = ((ULONG)buf[pos + 4] << 24) |
                         ((ULONG)buf[pos + 5] << 16) |
                         ((ULONG)buf[pos + 6] << 8) | buf[pos + 7];

            /* struct IControlPrefs: ic_Flags after four LONGs and two
             * WORDs */
            if (memcmp(buf + pos, "ICTL", 4) == 0 && size >= 24 &&
                pos + 8 + 24 <= len) {
                const UBYTE *p = buf + pos + 8 + 20;
                ULONG flags = ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) |
                              ((ULONG)p[2] << 8) | p[3];

                return (flags & (1UL << ICB_OPAQUEMOVE)) != 0;
            }
            pos += 8 + (LONG)size + (LONG)(size & 1);
        }
    }
    return 0;
}

static int spike_pf_carried_now(void)
{
    struct Screen *scr = LockPubScreen(NULL);
    ULONG comp = 0;

    if (scr == NULL) {
        return 0;
    }
    /* V53: before it, no compositing to keep the pixels apart */
    if (GetScreenAttr(scr, SA_Compositing, &comp, sizeof(comp)) == 0) {
        comp = 0;
    }
    UnlockPubScreen(NULL, scr);
    return comp == 0 && spike_pf_opaque_move();
}
#else
#define g_pf_carried 0
#endif

static void spike_apply_report(const struct ESnapReport *r)
{
    if (r->previewHide) {
        spike_preview_hide();
    }
    if (r->dragStarted) {
        spike_log("edgesnap: drag detected\n");
#ifdef ES_PREVIEW_PIXELS
        g_pf_carried = g_cfg.preview && spike_pf_carried_now();
        if (g_pf_carried) {
            spike_log("edgesnap: no frame for this drag: windows move "
                      "with their contents and the screen is not "
                      "composited\n");
        }
#endif
    }
    if (r->zoneChanged) {
        spike_log("edgesnap: zone -> %s\n", es_zone_name((int)r->zone));
    }
    if (r->previewShow && g_cfg.preview && !g_pf_carried &&
        r->previewScreen != NULL) {
        ESRect rect;

        rect.x = (int)r->previewRect.x;
        rect.y = (int)r->previewRect.y;
        rect.w = (int)r->previewRect.w;
        rect.h = (int)r->previewRect.h;
        spike_preview_show(r->previewScreen, &rect);
    }
    if (r->snapped) {
        /*
         * A new pair may have appeared - or an old one changed shape.
         * ChangeWindowBox() returns before the window has moved, so
         * asking immediately finds the window still at its old size
         * and no seam: wait a fifth of a second first.
         */
        Delay(10L);
        spike_divider_sync();
        if (r->snapResult == ES_OK) {
            spike_log("edgesnap: snap %p -> %s\n", (void *)r->snapWindow,
                      es_zone_name((int)r->snapZone));
        } else {
            spike_log("edgesnap: snap %p refused (%ld)\n",
                      (void *)r->snapWindow, (long)r->snapResult);
        }
    }
    if (g_drag_active != r->dragActive) {
        /* Entering a drag: never draw on a screen that has been
         * replaced. Leaving one: a good pen can be had again. */
        spike_accent_recheck();
    }
    g_drag_active = r->dragActive;
}

static void spike_engine_step(void)
{
    int new_press, new_move, new_release;
    struct ESnapReport r;


    new_press = (g_shared.presses != g_seen_presses);
    new_move = (g_shared.moves != g_seen_moves);
    new_release = (g_shared.releases != g_seen_releases);
    g_seen_presses = g_shared.presses;
    g_seen_moves = g_shared.moves;
    g_seen_releases = g_shared.releases;

#ifdef ES_SEAM_NO_WINDOW
    if (g_shared.seam_grabs != g_seen_grabs) {
        g_seen_grabs = g_shared.seam_grabs;
        if (g_seam.present && !g_divider_dragging) {
            struct ESnapReport rep;

            /* the handler swallowed a press on the lit seam, its screen
             * in front: from here the drag runs on the counters, and
             * the lit line becomes the one that follows the pointer.
             * No front check here: the press is gone already, and a
             * drag that did not start would let its release through
             * alone. A screen that came forward since is met by the
             * checks of the drag and of the release. */
            g_seam.hot = 0;
            g_shared.seam_hot = 0;
            g_seam.track = g_seam.line;
            g_divider_scr = g_seam.scr;
            g_divider_vertical = g_seam.vertical;
            g_divider_line = g_seam.line;
            g_divider_press = g_divider_vertical ?
                              (int)g_shared.seam_press_x :
                              (int)g_shared.seam_press_y;
            g_divider_moved = 0;
            g_divider_dragging = 1;
            g_shared.seam_dragging = 1;
            ES_CALL(ESnap_ResetInput)(&rep);
            spike_apply_report(&rep);
        }
    }
#endif
#ifdef ES_SEAM_DRAG_BLIND
    if (g_divider_dragging) {
        /*
         * AROS resizes its own windows as an outline and applies the
         * new size on release; the seam does the same. Resizing the
         * two windows live, step by step, left the console behind: the
         * strips it should have painted at every step came faster than
         * its redraw, and stayed pen 0. So only the line follows the
         * pointer, and the two windows change once, when the button
         * comes up: one new strip each, which they paint.
         */
        if (new_move && g_divider_scr != NULL &&
            !spike_divider_front(g_divider_scr)) {
            /* another screen in front: no line, nothing to move */
            spike_sl_hide();
            g_seam.track = g_divider_line;
        } else if (new_move && g_divider_scr != NULL) {
            LONG pos = g_divider_vertical ? (LONG)g_divider_scr->MouseX
                                          : (LONG)g_divider_scr->MouseY;

            if (pos != (LONG)g_divider_press) {
                g_divider_moved = 1;
            }
            if (pos < g_seam.min_pos) {
                pos = g_seam.min_pos;
            }
            if (pos > g_seam.max_pos) {
                pos = g_seam.max_pos;
            }
            if (g_divider_moved && (int)pos != g_seam.track) {
                ESRect r = g_seam.strip;

                if (g_divider_vertical) {
                    r.x = (int)pos - r.w / 2;
                } else {
                    r.y = (int)pos - r.h / 2;
                }
                spike_sl_hide();
                spike_sl_show(&r);
                g_seam.track = (int)pos;
            }
        }
        if (new_release) {
            spike_sl_hide();
            g_divider_dragging = 0;
            g_shared.seam_dragging = 0;
            /* The line moves only once the pointer has, so a click
             * leaves track on the line and moves nothing. */
            if (g_seam.track != g_divider_line &&
                spike_divider_front(g_divider_scr)) {
                LONG rc = ES_CALL(ESnap_MoveDividerAt)((LONG)g_divider_vertical,
                                                       (LONG)g_divider_line,
                                                       (LONG)g_seam.track);

                if (rc != ES_OK) {
                    spike_log("edgesnap: divider gone (%ld)\n", (long)rc);
                }
            }
            Delay(10L);                      /* the windows settle */
            /* Refresh the geometry, but leave the line dark while the
             * resized windows may still be repainting. The next real
             * pointer move calls spike_divider_hover() and may light it. */
            spike_seam_query();
            spike_divider_pass_focus();
            spike_log_flush();
        }
        return;   /* the engine sits this one out */
    }
#endif

    /*
     * The frame comes down BEFORE the release reaches the library. The
     * library snaps the window inside that very call, and putting the
     * saved pixels back afterwards races Intuition: where the window
     * has already moved, the restore paints strips of the old
     * background across it. Taken down now, the pixels go back exactly
     * where they were read, with the window still at its old place.
     */
    if (new_release && g_drag_active) {
        spike_preview_hide();
    }

    {
        static LONG seen_dx, seen_dy;
        LONG dx = (LONG)g_shared.raw_dx - seen_dx;
        LONG dy = (LONG)g_shared.raw_dy - seen_dy;

        seen_dx += dx;
        seen_dy += dy;
        if ((dx != 0 || dy != 0) && ES_LIB_REV >= 7) {
            ES_CALL(ESnap_FeedMotion)(dx, dy);
        }
    }
    ES_CALL(ESnap_FeedInput)((ULONG)new_press, (ULONG)new_move,
                             (ULONG)new_release, g_shared.quals, &r);
    spike_apply_report(&r);

    if (g_drag_active) {
        spike_preview_refresh();
    }
    if (new_move && !g_drag_active) {
        spike_divider_hover();
    }

    /*
     * Every released drag can have broken the pair - a window dragged
     * away, resized, or closed. The library checks the pair against
     * the live windows, so asking again here is what makes the handle
     * disappear when the seam stops existing. A window closed by this
     * very release (its close gadget sits beside the seam) is still
     * going: wait for it as the snap path waits for the box, so it is
     * gone by the time we ask, and the handle is not stacked against it.
     */
    if (new_release && !r.snapped) {
        Delay(10L);
        spike_divider_sync();
        spike_log_flush();
    }

    /* console output only when no drag is in flight (see spike_log) */
    if (!g_drag_active) {
        spike_log_flush();
    }
}

/* ------------------------------------------------------- diagnostics */

/*
 * Window dump (ctrl alt d as it comes): every window of the active
 * screen with geometry,
 * flags and the panel-policy verdict, plus the resulting usable area.
 * This is the ground-truth probe for tuning dock detection on real
 * systems: collect under LockIBase, print after unlocking.
 */

#define ES_DUMP_MAX 24

struct WinDumpItem {
    ESRect box;
    ULONG flags;
    char title[28];
    int skipped;  /* 0 candidate, 1 ours, 2 excluded by flags */
};

static void spike_dump_windows(void)
{
    struct WinDumpItem items[ES_DUMP_MAX];
    ESRect usable;
    ESInsets ins;
    ESRect scrrect;
    ULONG ilock;
    struct Screen *scr;
    struct Window *w;
    int n = 0, scrw = 0, scrh = 0, bar = 0, i;

    usable.x = usable.y = usable.w = usable.h = 0;
    ins.l = ins.t = ins.r = ins.b = 0;

    ilock = LockIBase(0);
    scr = ES_IBASE->ActiveScreen;
    if (scr != NULL) {
        scrw = scr->Width;
        scrh = scr->Height;
        bar = scr->BarHeight;
        for (w = scr->FirstWindow; w != NULL && n < ES_DUMP_MAX;
             w = w->NextWindow) {
            struct WinDumpItem *it = &items[n];
            const char *src;
            int t = 0;

            it->box.x = w->LeftEdge;
            it->box.y = w->TopEdge;
            it->box.w = w->Width;
            it->box.h = w->Height;
            it->flags = w->Flags;
            src = (const char *)w->Title;
            if (src != NULL) {
                for (; t < 27 && src[t] != '\0'; t++) {
                    it->title[t] = src[t];
                }
            }
            it->title[t] = '\0';
            if (spike_is_preview_win(w)) {
                it->skipped = 1;
            } else if ((w->Flags & (WFLG_DRAGBAR | WFLG_SIZEGADGET)) != 0) {
                /* the library's own filter: backdrop panels count */
                it->skipped = 2;
            } else if (w->UserPort != NULL &&
                       w->UserPort->mp_SigTask != NULL &&
                       es_panel_owner_is_notifier((const char *)
                           ((struct Task *)w->UserPort->mp_SigTask)
                               ->tc_Node.ln_Name)) {
                /* the library's too: a notification is never a dock */
                it->skipped = 3;
            } else {
                it->skipped = 0;
            }
            n++;
        }

    }
    UnlockIBase(ilock);

    /* Outside the lock: the library takes LockIBase itself. */
    if (scr != NULL) {
        struct ESnapArea area;

        if (ES_CALL(ESnap_QueryScreenArea)(scr, &area) == ES_OK) {
            usable.x = (int)area.usable.x;
            usable.y = (int)area.usable.y;
            usable.w = (int)area.usable.w;
            usable.h = (int)area.usable.h;
            ins.l = (int)area.insetLeft;
            ins.t = (int)area.insetTop;
            ins.r = (int)area.insetRight;
            ins.b = (int)area.insetBottom;
        }
    }

    spike_log_flush();
    if (scr == NULL) {
        spike_out("edgesnap: dump: no active screen\n");
        return;
    }
    scrrect.x = 0;
    scrrect.y = 0;
    scrrect.w = scrw;
    scrrect.h = scrh;
    spike_out("edgesnap: --- window dump, screen %dx%d barheight %d ---\n",
           scrw, scrh, bar);
    for (i = 0; i < n; i++) {
        struct WinDumpItem *it = &items[i];
        const char *verdict;
        int depth = 0;

        /*
         * The verdict per window, not just the total. A dump that says
         * only "candidate" leaves the reader to guess which window ate
         * the screen; es_panel_classify() is exposed for exactly this,
         * so a single dump from a puzzled user is now conclusive.
         */
        if (it->skipped == 1) {
            verdict = "ours";
        } else if (it->skipped == 2) {
            verdict = "skip:flags";
        } else if (it->skipped == 3) {
            verdict = "skip:notify";
        } else {
            verdict = es_panel_edge_name(es_panel_classify(&scrrect,
                                                           &it->box));
            depth = es_panel_depth(&scrrect, &it->box);
        }
        if (depth > 0) {
            spike_out("edgesnap: %4d,%4d %4dx%4d flags %08lx %-11s "
                      "reserves %4d  \"%s\"\n",
                      it->box.x, it->box.y, it->box.w, it->box.h,
                      (unsigned long)it->flags, verdict, depth, it->title);
        } else {
            spike_out("edgesnap: %4d,%4d %4dx%4d flags %08lx %-11s "
                      "              \"%s\"\n",
                      it->box.x, it->box.y, it->box.w, it->box.h,
                      (unsigned long)it->flags, verdict, it->title);
        }
    }
    spike_out("edgesnap: insets l=%d t=%d r=%d b=%d -> usable %d,%d %dx%d\n",
           ins.l, ins.t, ins.r, ins.b,
           usable.x, usable.y, usable.w, usable.h);
    spike_out("edgesnap: input action calls %lu; presses %lu releases %lu; classes seen:"
              " raw-mouse %lu raw-key %lu newpointerpos %lu pointerpos %lu"
              " other %lu\n",
              (unsigned long)g_shared.diag_calls,
              (unsigned long)g_shared.presses,
              (unsigned long)g_shared.releases,
              (unsigned long)g_shared.diag_class[IECLASS_RAWMOUSE & 15],
              (unsigned long)g_shared.diag_class[IECLASS_RAWKEY & 15],
              (unsigned long)g_shared.diag_class[IECLASS_NEWPOINTERPOS & 15],
              (unsigned long)g_shared.diag_class[IECLASS_POINTERPOS & 15],
              (unsigned long)(g_shared.diag_class[IECLASS_TIMER & 15] +
                              g_shared.diag_class[IECLASS_GADGETDOWN & 15] +
                              g_shared.diag_class[IECLASS_GADGETUP & 15] +
                              g_shared.diag_class[IECLASS_MENULIST & 15] +
                              g_shared.diag_class[IECLASS_DISKREMOVED & 15]));
    fflush(stdout);
}

/* --------------------------------------------- the library we drive */

/*
 * Something went wrong badly enough that EdgeSnap will not run, and the
 * user has to be told SOMEWHERE.
 *
 * The startup line is "Run >NIL: C:EdgeSnap", which is right - nobody
 * wants a console at boot - but it also throws away every word we
 * write. A MorphOS user reported EdgeSnap simply doing nothing after an
 * install, with no way to find out why, and there was none: every
 * failure path here printed to a console that was not there.
 *
 * A requester is intrusive, which is exactly what is wanted for a
 * program that has decided not to start. It appears once, never during
 * normal use.
 */
static void spike_fatal(const char *text)
{
    struct EasyStruct es;

    spike_out("edgesnap: %s\n", text);
    if (IntuitionBase == NULL) {
        return;                 /* too early: nothing to draw on */
    }
    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (APTR)"EdgeSnap";
    es.es_TextFormat = (APTR)"%s";
    es.es_GadgetFormat = (APTR)ES_T("OK");
    /* The log line above stays English; the requester is the user's. */
    text = es_tr(text);
    EasyRequestArgs(NULL, &es, NULL, (APTR)&text);
}

#if defined(ES_STATIC_CORE)
static int spike_open_edgesnap(void)
{
    /* The body wants Intuition open, which the commodity has done by
     * now, and its own init: the same two things the library glue
     * does in LibOpen(). */
    if (!esb_init()) {
        spike_fatal(ES_N("EdgeSnap could not initialise its snapping core."));
        return 0;
    }
    return 1;
}

static void spike_close_edgesnap(void)
{
    esb_cleanup();
}
#else
static int spike_open_edgesnap(void)
{
    EdgeSnapBase = OpenLibrary("edgesnap.library", ES_API_VERSION);
    if (EdgeSnapBase == NULL) {
        spike_fatal(ES_N("edgesnap.library could not be opened.\n\n"
                         "It belongs in LIBS:. If EdgeSnap was installed "
                         "and this still happens, the installation did "
                         "not finish."));
        return 0;
    }
    /*
     * Version 2 is not enough: this commodity calls vectors appended
     * after 2.2, and OpenLibrary() checks only the version. A library
     * that is 2.x but older than the vectors we use would take the call
     * into a jump table entry that is not there - on MorphOS a 68k
     * illegal instruction at PC 0x4e, which is how an installer that
     * replaced the commodity but kept a same-version library crashed
     * on the first seam drag (2026-09-02).
     */
    if (ES_LIB_REV < ES_LIB_MIN_REVISION) {
        spike_fatal(ES_N("edgesnap.library is older than this EdgeSnap "
                         "needs.\n\nInstall the package again: the library "
                         "in LIBS: must be replaced along with the "
                         "commodity."));
        CloseLibrary(EdgeSnapBase);
        EdgeSnapBase = NULL;
        return 0;
    }
#ifdef __amigaos4__
    IEdgeSnap = (struct EdgeSnapIFace *)
        GetInterface(EdgeSnapBase, "main", 1, NULL);
    if (IEdgeSnap == NULL) {
        spike_fatal(ES_N("edgesnap.library is there but has no main "
                         "interface.\n\nIt is probably an older version "
                         "than this EdgeSnap needs: install the package "
                         "again."));
        CloseLibrary(EdgeSnapBase);
        EdgeSnapBase = NULL;
        return 0;
    }
#endif
    /*
     * The commodity is the drag engine's owner (2.10): from now on the
     * library takes the input from this task only, and a tiler's
     * ESnap_Enable cannot switch us off. An older library has no
     * roles and behaves as it always did.
     */
    if (ES_LIB_REV >= 10) {
        LONG rc = ES_CALL(ESnap_RegisterClient)("EdgeSnap", ES_CL_ENGINE,
                                                &g_client_id);
        if (rc != ES_OK) {
            g_client_id = 0;
            spike_out("edgesnap: another client owns the drag engine "
                      "(%ld): drags will do nothing until it lets go\n",
                      (long)rc);
        }
    }
    return 1;
}

static void spike_close_edgesnap(void)
{
    if (g_client_id != 0 && EdgeSnapBase != NULL) {
        ES_CALL(ESnap_UnregisterClient)(g_client_id);
        g_client_id = 0;
    }
#ifdef __amigaos4__
    if (IEdgeSnap != NULL) {
        DropInterface((struct Interface *)IEdgeSnap);
        IEdgeSnap = NULL;
    }
#endif
    if (EdgeSnapBase != NULL) {
        CloseLibrary(EdgeSnapBase);
        EdgeSnapBase = NULL;
    }
}
#endif /* ES_STATIC_CORE */

/*
 * Preferences are a frontend concern (files, arguments, tooltypes), so
 * the commodity parses them and hands the library the result as tags -
 * the same road any other client would take.
 */
static void spike_push_config(void)
{
    struct TagItem tags[20];
    int n = 0;
    int corner_div = g_cfg.engine.corner_div;

    /*
     * 0 and 1, the corner itself, are 2.19's. An older library in
     * LIBS: refuses them, and every other tag of the call with them,
     * so it gets the band it had as its default.
     */
    if (corner_div < 2 && ES_LIB_REV < 19) {
        corner_div = 4;
    }
    tags[n].ti_Tag = ES_OPT_EdgePx;
    tags[n++].ti_Data = (ULONG)g_cfg.engine.edge_px;
    tags[n].ti_Tag = ES_OPT_CornerDiv;
    tags[n++].ti_Data = (ULONG)corner_div;
    tags[n].ti_Tag = ES_OPT_DragMinPx;
    tags[n++].ti_Data = (ULONG)g_cfg.engine.drag_min_px;
    tags[n].ti_Tag = ES_OPT_Zones;
    tags[n++].ti_Data = (ULONG)g_cfg.engine.zones_mask;
    tags[n].ti_Tag = ES_OPT_MarginLeft;
    tags[n++].ti_Data = (ULONG)g_cfg.margin.l;
    tags[n].ti_Tag = ES_OPT_MarginTop;
    tags[n++].ti_Data = (ULONG)g_cfg.margin.t;
    tags[n].ti_Tag = ES_OPT_MarginRight;
    tags[n++].ti_Data = (ULONG)g_cfg.margin.r;
    tags[n].ti_Tag = ES_OPT_MarginBottom;
    tags[n++].ti_Data = (ULONG)g_cfg.margin.b;
    tags[n].ti_Tag = ES_OPT_PanelDetect;
    tags[n++].ti_Data = (ULONG)g_cfg.panel_detect;
    tags[n].ti_Tag = ES_OPT_PanelMargin;
    tags[n++].ti_Data = (ULONG)g_cfg.panel_margin;
    tags[n].ti_Tag = ES_OPT_Preview;
    tags[n++].ti_Data = (ULONG)g_cfg.preview;
    tags[n].ti_Tag = ES_OPT_BypassQual;
    tags[n++].ti_Data = (ULONG)g_cfg.bypass_qual;
    /* 2.13 and later listen to this one; an older library ignores it,
     * which is the contract for a tag it does not know. */
    tags[n].ti_Tag = ES_OPT_CycleSizes;
    tags[n++].ti_Data = (ULONG)g_cfg.cycle_sizes;
    tags[n].ti_Tag = ES_OPT_Animate;
    tags[n++].ti_Data = (ULONG)g_cfg.animate;
    /* 2.24 and later; an older library ignores it, as above */
    tags[n].ti_Tag = ES_OPT_DragRestore;
    tags[n++].ti_Data = (ULONG)g_cfg.drag_restore;
    /* 2.26 and later; an older library ignores it and keeps its 24 */
    tags[n].ti_Tag = ES_OPT_PushPx;
    tags[n++].ti_Data = (ULONG)g_cfg.engine.push_px;
    tags[n].ti_Tag = TAG_DONE;
    tags[n].ti_Data = 0;

    if (ES_CALL(ESnap_SetOptionsA)(tags) != ES_OK) {
        spike_out("edgesnap: the library refused some preferences\n");
    }
}

/* "corner 1/4" for a band, "corner only" for the corner itself. */
static const char *spike_corner_words(void)
{
    static char buf[16];

    if (g_cfg.engine.corner_div <= 1) {
        return "only";
    }
    sprintf(buf, "1/%d", g_cfg.engine.corner_div);
    return buf;
}

/*
 * Preferences changed under us. dos.library tells us the file was
 * written; who wrote it does not matter - the preferences window, an
 * editor, or a script - so there is nothing to co-ordinate with and no
 * protocol to get wrong.
 */
static void spike_config_reload(void)
{
    int old_pri = g_cx_pri;

    spike_config_load(g_argc, g_argv);
    if (g_broker != NULL && g_cx_pri != old_pri) {
        SetCxObjPri(g_broker, (LONG)g_cx_pri);
    }
    spike_push_config();
    spike_hotkeys_rebuild();
    spike_out("edgesnap: preferences reloaded: zones %04x, edge %d px, "
              "corner %s, drag %d px, push %d px,\n",
              (unsigned)g_cfg.engine.zones_mask, g_cfg.engine.edge_px,
              spike_corner_words(), g_cfg.engine.drag_min_px,
              g_cfg.engine.push_px);
    spike_out("edgesnap:        preview %s, panel detect %s (margin %d), "
              "width cycle %s, glide %s,\n",
              g_cfg.preview ? "on" : "off",
              g_cfg.panel_detect ? "on" : "off", g_cfg.panel_margin,
              g_cfg.cycle_sizes ? "on" : "off",
              g_cfg.animate ? "on" : "off");
    spike_out("edgesnap:        drag restore %s\n",
              g_cfg.drag_restore ? "on" : "off");
    spike_hotkeys_print();
}

/* ------------------------------------------------------------ commodity */

#define HK_SNAP_LEFT   1
#define HK_SNAP_RIGHT  2
#define HK_SNAP_MAX    3
#define HK_RESTORE     4
#define HK_DUMP        5
#define HK_FRAME       6   /* the preview frame, no drag */
#define HK_CENTRE      7   /* its own size, in the middle */
/* The selector's hotkey is ctrl alt z as it comes. It began on ctrl
 * alt space, but MorphOS's keymap switch took it on real hardware
 * (2026-09-25). The user can now choose around such conflicts. */
#define HK_SELECT      8
#define HK_TOPLEFT     9
#define HK_TOPRIGHT   10
#define HK_BOTTOMLEFT 11
#define HK_BOTTOMRIGHT 12
#define HK_PREFS      13

static const struct {
    const char *name;
    LONG id;
} spike_hotkey_action[ES_HOTKEY_COUNT] = {
    { "HOTKEYLEFT", HK_SNAP_LEFT }, { "HOTKEYRIGHT", HK_SNAP_RIGHT },
    { "HOTKEYMAX", HK_SNAP_MAX }, { "HOTKEYTOPLEFT", HK_TOPLEFT },
    { "HOTKEYTOPRIGHT", HK_TOPRIGHT }, { "HOTKEYBOTTOMLEFT", HK_BOTTOMLEFT },
    { "HOTKEYBOTTOMRIGHT", HK_BOTTOMRIGHT }, { "HOTKEYCENTRE", HK_CENTRE },
    { "HOTKEYRESTORE", HK_RESTORE }, { "HOTKEYSELECT", HK_SELECT },
    { "CX_POPKEY", HK_PREFS }, { "HOTKEYDUMP", HK_DUMP },
    { "HOTKEYFRAME", HK_FRAME }
};

static CxObj *spike_add_hotkey(STRPTR descr, int index)
{
    CxObj *filter = CxFilter(descr);
    CxObj *sender;
    CxObj *eat;
    LONG error;

    if (filter == NULL) {
        spike_out("edgesnap: no memory for hotkey %s\n", (char *)descr);
        return NULL;
    }
    error = CxObjError(filter);
    if (error != 0) {
        spike_out("edgesnap: skipping %s=%s (%s)\n",
                  spike_hotkey_action[index].name, (char *)descr,
                  (error & COERR_BADFILTER) ? "bad input description" :
                                               "filter error");
        DeleteCxObjAll(filter);
        return NULL;
    }
    sender = CxSender(g_hotkey_port, spike_hotkey_action[index].id);
    eat = CxTranslate(NULL);
    if (sender == NULL || eat == NULL) {
        if (sender != NULL) { DeleteCxObjAll(sender); }
        if (eat != NULL) { DeleteCxObjAll(eat); }
        DeleteCxObjAll(filter);
        spike_out("edgesnap: no memory for %s=%s\n",
                  spike_hotkey_action[index].name, (char *)descr);
        return NULL;
    }
    AttachCxObj(filter, sender);
    AttachCxObj(filter, eat);
    if (CxObjError(filter) != 0) {
        DeleteCxObjAll(filter);
        spike_out("edgesnap: could not build %s=%s\n",
                  spike_hotkey_action[index].name, (char *)descr);
        return NULL;
    }
    return filter;
}

/* Compare the expression's fields, never its structure padding. */
static int spike_same_key(const struct InputXpression *a,
                            const struct InputXpression *b)
{
    return a->ix_Version == b->ix_Version && a->ix_Class == b->ix_Class &&
           a->ix_Code == b->ix_Code && a->ix_CodeMask == b->ix_CodeMask &&
           a->ix_Qualifier == b->ix_Qualifier &&
           a->ix_QualMask == b->ix_QualMask && a->ix_QualSame == b->ix_QualSame;
}

static void spike_hotkeys_rebuild(void)
{
    struct InputXpression parsed[ES_HOTKEY_COUNT];
    int i, j;

    /* Remove only the filters. The broker and CxCustom keep seeing
     * mouse facts, especially a button release during an open drag.
     * DeleteCxObjAll takes a filter out of the broker's list first,
     * under the semaphore the commodities input handler holds while it
     * runs the objects (AROS: removecxobj.c), so it never pulls one out
     * from under an event in flight. */
    for (i = 0; i < ES_HOTKEY_COUNT; i++) {
        if (g_hotkey_filter[i] != NULL) {
            DeleteCxObjAll(g_hotkey_filter[i]);
            g_hotkey_filter[i] = NULL;
        }
    }
    memset(parsed, 0, sizeof(parsed));
    for (i = 0; i < ES_HOTKEY_COUNT; i++) {
        CxObj *filter;
        const char *text = g_keys.key[i];

        if (*text == '\0') {
            continue;
        }
        /* Check CxObjError before attaching anything to the broker:
         * a refused key must never poison the engine's object tree. */
        filter = spike_add_hotkey((STRPTR)text, i);
        if (filter == NULL) {
            continue;
        }
        if (ParseIX((STRPTR)text, &parsed[i]) != 0) {
            spike_out("edgesnap: skipping %s=%s (bad input description)\n",
                      spike_hotkey_action[i].name, text);
            DeleteCxObjAll(filter);
            continue;
        }
        /* Qualifier order in the original description is immaterial. */
        for (j = 0; j < i; j++) {
            if (g_hotkey_filter[j] != NULL &&
                spike_same_key(&parsed[i], &parsed[j])) {
                break;
            }
        }
        if (j < i) {
            spike_out("edgesnap: skipping %s=%s: same key as %s\n",
                      spike_hotkey_action[i].name, text,
                      spike_hotkey_action[j].name);
            DeleteCxObjAll(filter);
            continue;
        }
        AttachCxObj(g_broker, filter);
        g_hotkey_filter[i] = filter;
    }
}

static void spike_hotkeys_print(void)
{
    int i;

    spike_out("edgesnap: hotkeys in force:\n");
    for (i = 0; i < ES_HOTKEY_COUNT; i++) {
        /* three to a line, each line indented, "; " between them */
        spike_out("%s%s=%s%s", (i % 3) == 0 ? "  " : "",
                  spike_hotkey_action[i].name,
                  g_hotkey_filter[i] != NULL ? g_keys.key[i] : "none",
                  (i % 3) == 2 || i == ES_HOTKEY_COUNT - 1 ? "\n" : "; ");
    }
}

#ifdef ES_PREFS_BUILTIN
/*
 * On AROS the preferences window is part of the commodity, as in the
 * system's own: Exchange's Show, the popkey, the ARexx port and a second
 * start all come here. It saves the file like any editor, and the notify
 * on ENV: brings the new settings back to us.
 */
static void spike_open_prefs(void)
{
    if (!esw_open()) {
        spike_out("edgesnap: could not start the preferences\n");
    }
}
#else
/*
 * On AmigaOS 4 and MorphOS the preferences window is a program of its
 * own, where the installer puts it: Exchange's Show, the popkey and the
 * ARexx port all open it here. It is started through the Shell and left to run,
 * so nothing here waits for it and it reaches us the way any editor of
 * the file does. A missing program is said, since an asynchronous start
 * would fail in a Shell nobody sees.
 *
 * Without an installer the two programs stay side by side in one
 * drawer, as the archive has them. So when there is no
 * SYS:Prefs/EdgeSnap, the EdgeSnapPrefs beside this program is
 * opened instead.
 */
static void spike_open_prefs(void)
{
    /* The beside-us path is written out in full: the command runs in a
     * Shell of its own, where PROGDIR: would be that Shell's drawer. */
    static char beside[512];
    const char *prog = NULL;
    BPTR lock;
    BPTR in;
    BPTR out;
    LONG rc = -1;

    lock = Lock((STRPTR)"SYS:Prefs/EdgeSnap", ACCESS_READ);
    if (lock != 0) {
        UnLock(lock);
        prog = "SYS:Prefs/EdgeSnap";
    } else if (GetProgramDir() != 0 &&
               NameFromLock(GetProgramDir(), (STRPTR)beside,
                            (LONG)sizeof(beside)) &&
               AddPart((STRPTR)beside, (STRPTR)"EdgeSnapPrefs",
                       (ULONG)sizeof(beside))) {
        lock = Lock((STRPTR)beside, ACCESS_READ);
        if (lock != 0) {
            UnLock(lock);
            prog = beside;
        }
    }
    if (prog == NULL) {
        spike_out("edgesnap: there is no SYS:Prefs/EdgeSnap to open\n");
        return;
    }
    in = Open((STRPTR)"NIL:", MODE_OLDFILE);
    out = Open((STRPTR)"NIL:", MODE_NEWFILE);
    if (in != 0 && out != 0) {
        /* quoted, for a drawer whose name has a space */
        static char cmd[sizeof(beside) + 2];
        cmd[0] = '"';
        strcpy(cmd + 1, prog);
        strcat(cmd, "\"");
        rc = SystemTags((STRPTR)cmd,
                        SYS_Input, in,
                        SYS_Output, out,
                        SYS_Asynch, TRUE,
                        NP_StackSize, 65536,
                        TAG_DONE);
    }
    if (rc == -1) {
        /* not started: the two handles are still ours */
        if (in != 0) {
            Close(in);
        }
        if (out != 0) {
            Close(out);
        }
        spike_out("edgesnap: could not start the preferences\n");
    }
}
#endif

static void spike_divider_sync(void);

/* Active window, for the hotkeys: the library re-validates it anyway. */
static struct Window *spike_active_window(void)
{
    ULONG ilock;
    struct Window *win;

    ilock = LockIBase(0);
    win = ES_IBASE->ActiveWindow;
    UnlockIBase(ilock);
    return win;
}


/* ------------------------------------------------------------- selector */

/*
 * The selector: a palette that is the map of the screen. Nine cells in
 * three rows, each in the place the window would go: the corners in
 * the corners, the halves at the sides, maximise at the top in the
 * middle (the top edge maximises in a drag too), the centre in the
 * middle, and "put it back" at the bottom. Each cell shows a miniature
 * of its zone, drawn by the same
 * geometry that places the window, so the picture cannot lie.
 *
 * It opens under the pointer on the selector's hotkey (ctrl alt z as
 * it comes), takes the mouse and cursor keys, and goes away on a
 * choice, on Esc or the right button,
 * on the hotkey again, or when anything else is activated. Plain
 * Intuition and graphics.library, so it is the same window on all
 * three systems, and the choice goes through the calls the hotkeys
 * use. It acts on the window that was active when it opened, held by
 * serial where the library gives one: a window may go away while the
 * palette is up, and the library is the one that knows.
 */
#define SEL_CELL_W   36
#define SEL_CELL_H   24
#define SEL_GAP       4
#define SEL_PAD       6
#define SEL_COLS      3
#define SEL_ROWS      3
#define SEL_CELLS    (SEL_COLS * SEL_ROWS)
#define SEL_W  (SEL_PAD * 2 + SEL_COLS * SEL_CELL_W + (SEL_COLS - 1) * SEL_GAP)
#define SEL_H  (SEL_PAD * 2 + SEL_ROWS * SEL_CELL_H + (SEL_ROWS - 1) * SEL_GAP)
#define SEL_RESTORE  (-1)              /* the cell that puts it back */
#define SEL_HOME      4                /* the middle cell, under the pointer */

static const int sel_zone[SEL_CELLS] = {
    ES_ZONE_TOP_LEFT,    ES_ZONE_MAX,    ES_ZONE_TOP_RIGHT,
    ES_ZONE_LEFT,        ES_ZONE_CENTRE, ES_ZONE_RIGHT,
    ES_ZONE_BOTTOM_LEFT, SEL_RESTORE,    ES_ZONE_BOTTOM_RIGHT
};

static struct Window *g_selector;

static struct Selector {
    struct Window *target;   /* active when the palette opened */
    ULONG serial;            /* its serial, 0 when the library has none */
    int hot;                 /* the highlighted cell, -1 for none */
    LONG pen_bg;             /* the screen's own pens, taken when it opens */
    LONG pen_line;
} g_sel;

static void spike_sel_cell(int i, ESRect *r)
{
    r->x = SEL_PAD + (i % SEL_COLS) * (SEL_CELL_W + SEL_GAP);
    r->y = SEL_PAD + (i / SEL_COLS) * (SEL_CELL_H + SEL_GAP);
    r->w = SEL_CELL_W;
    r->h = SEL_CELL_H;
}

static int spike_sel_cell_at(int x, int y)
{
    ESRect r;
    int i;

    for (i = 0; i < SEL_CELLS; i++) {
        spike_sel_cell(i, &r);
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
            return i;
        }
    }
    return -1;
}

static void spike_sel_box(struct RastPort *rp, const ESRect *r)
{
    Move(rp, r->x, r->y);
    Draw(rp, r->x + r->w - 1, r->y);
    Draw(rp, r->x + r->w - 1, r->y + r->h - 1);
    Draw(rp, r->x, r->y + r->h - 1);
    Draw(rp, r->x, r->y);
}

static void spike_sel_paint(void)
{
    struct RastPort *rp;
    ESRect whole;
    int i;

    if (g_selector == NULL) {
        return;
    }
    rp = g_selector->RPort;
    SetDrMd(rp, JAM1);
    SetAPen(rp, (ULONG)g_sel.pen_bg);
    RectFill(rp, 0, 0, SEL_W - 1, SEL_H - 1);
    SetAPen(rp, (ULONG)g_sel.pen_line);
    whole.x = 0;
    whole.y = 0;
    whole.w = SEL_W;
    whole.h = SEL_H;
    spike_sel_box(rp, &whole);
    for (i = 0; i < SEL_CELLS; i++) {
        ESRect c, z;
        LONG pen = (i == g_sel.hot) ? g_accent.pen : g_sel.pen_line;

        spike_sel_cell(i, &c);
        SetAPen(rp, (ULONG)pen);
        spike_sel_box(rp, &c);
        /* the miniature: the zone inside the cell, by the real geometry */
        c.x += 3;
        c.y += 3;
        c.w -= 6;
        c.h -= 6;
        if (sel_zone[i] == SEL_RESTORE) {
            z.w = c.w / 2;
            z.h = c.h / 2;
            z.x = c.x + c.w / 4;
            z.y = c.y + c.h / 4;
            spike_sel_box(rp, &z);     /* a window, wherever it was */
        } else {
            if (sel_zone[i] == ES_ZONE_CENTRE) {
                ESRect w;

                w.x = 0;
                w.y = 0;
                w.w = c.w / 2;
                w.h = c.h / 2;
                es_centre_rect(&c, &w, 0, 0, 0, 0, &z);
            } else {
                es_zone_rect(sel_zone[i], &c, &z);
            }
            RectFill(rp, z.x, z.y, z.x + z.w - 1, z.y + z.h - 1);
        }
    }
}

/* The window the palette acts on, as the library sees it now. */
static struct Window *spike_sel_target(void)
{
    struct Window *w = NULL;

    if (g_sel.serial != 0) {
        if (ES_CALL(ESnap_FindWindow)(g_sel.serial, &w) != ES_OK) {
            return NULL;
        }
        return w;
    }
    return g_sel.target;   /* an old library: the call validates it */
}

static void spike_sel_close(void)
{
    struct IntuiMessage *im;
    struct Window *target;

    if (g_selector == NULL) {
        return;
    }
    while ((im = (struct IntuiMessage *)GetMsg(g_selector->UserPort)) != NULL) {
        ReplyMsg((struct Message *)im);
    }
    CloseWindow(g_selector);
    g_selector = NULL;
    spike_publish_ignored();
    /* The keyboard goes back where it was, when that window is still
     * there; without a serial nobody can say, so it is left alone. */
    if (g_sel.serial != 0 && (target = spike_sel_target()) != NULL) {
        ActivateWindow(target);
    }
}

static void spike_after_snap(LONG rc);

static void spike_sel_choose(int i)
{
    struct Window *target;
    int zone;
    LONG rc;

    if (i < 0 || i >= SEL_CELLS) {
        return;
    }
    zone = sel_zone[i];
    target = spike_sel_target();
    spike_sel_close();
    if (target == NULL) {
        spike_out("edgesnap: the window went away\n");
        return;
    }
    if (zone == SEL_RESTORE) {
        rc = ES_CALL(ESnap_UnsnapWindow)(target);
    } else {
        rc = ES_CALL(ESnap_SnapWindow)(target, (ULONG)zone);
    }
    spike_after_snap(rc);
}

static void spike_sel_open(void)
{
    struct Screen *scr;
    struct DrawInfo *dri;
    struct Window *target = spike_active_window();
    int x, y, mx, my;

    if (target == NULL) {
        spike_out("edgesnap: no active window\n");
        return;
    }
    spike_accent_recheck();
    scr = LockPubScreen(NULL);
    if (scr == NULL) {
        return;
    }
    g_sel.target = target;
    g_sel.serial = 0;
    if (ES_LIB_REV >= 6) {
        ULONG serial = 0;

        if (ES_CALL(ESnap_QueryWindowSerial)(target, &serial) == ES_OK) {
            g_sel.serial = serial;
        }
    }
    g_sel.pen_bg = 0;
    g_sel.pen_line = 1;
    dri = GetScreenDrawInfo(scr);
    if (dri != NULL) {
        if (dri->dri_NumPens > BACKGROUNDPEN) {
            g_sel.pen_bg = dri->dri_Pens[BACKGROUNDPEN];
            g_sel.pen_line = dri->dri_Pens[SHADOWPEN];
        }
        FreeScreenDrawInfo(scr, dri);
    }
    /* under the pointer, whole, on the screen */
    mx = scr->MouseX;
    my = scr->MouseY;
    x = mx - SEL_W / 2;
    y = my - SEL_H / 2;
    if (x + SEL_W > scr->Width) {
        x = scr->Width - SEL_W;
    }
    if (y + SEL_H > scr->Height) {
        y = scr->Height - SEL_H;
    }
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    g_selector = OpenWindowTags(NULL,
                                WA_CustomScreen, scr,
                                WA_Left, x,
                                WA_Top, y,
                                WA_Width, SEL_W,
                                WA_Height, SEL_H,
                                WA_Flags, WFLG_BORDERLESS |
                                          WFLG_SMART_REFRESH |
                                          WFLG_ACTIVATE |
                                          WFLG_RMBTRAP |
                                          WFLG_REPORTMOUSE,
                                WA_IDCMP, IDCMP_MOUSEBUTTONS |
                                          IDCMP_MOUSEMOVE |
                                          IDCMP_RAWKEY |
                                          IDCMP_INACTIVEWINDOW |
                                          IDCMP_REFRESHWINDOW,
                                TAG_DONE);
    UnlockPubScreen(NULL, scr);
    if (g_selector == NULL) {
        spike_out("edgesnap: the selector would not open\n");
        return;
    }
    g_sel.hot = spike_sel_cell_at(mx - x, my - y);
    if (g_sel.hot < 0) {
        g_sel.hot = SEL_HOME;
    }
    spike_publish_ignored();
    spike_sel_paint();
}

/*
 * One IDCMP round for the palette. A choice is made on the button's
 * release, never on its press: closing a window under a held button
 * froze AROS once (the seam handle, 2026-09-05).
 */
static void spike_sel_events(void)
{
    struct IntuiMessage *im;

    while (g_selector != NULL &&
           (im = (struct IntuiMessage *)GetMsg(g_selector->UserPort)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        int mx = im->MouseX, my = im->MouseY;

        ReplyMsg((struct Message *)im);
        if (cls == IDCMP_REFRESHWINDOW) {
            BeginRefresh(g_selector);
            spike_sel_paint();
            EndRefresh(g_selector, TRUE);
        } else if (cls == IDCMP_INACTIVEWINDOW) {
            spike_sel_close();
        } else if (cls == IDCMP_MOUSEMOVE) {
            int hot = spike_sel_cell_at(mx, my);

            if (hot != g_sel.hot) {
                g_sel.hot = hot;
                spike_sel_paint();
            }
        } else if (cls == IDCMP_MOUSEBUTTONS) {
            if (code == SELECTUP) {
                int hit = spike_sel_cell_at(mx, my);

                if (hit >= 0) {
                    spike_sel_choose(hit);
                }
            } else if (code == MENUDOWN) {
                spike_sel_close();       /* the right button says no */
            }
        } else if (cls == IDCMP_RAWKEY && (code & 0x80) == 0) {
            int hot = g_sel.hot < 0 ? SEL_HOME : g_sel.hot;
            int row = hot / SEL_COLS, col = hot % SEL_COLS;

            switch (code) {
            case 0x4C:                                     /* cursor up */
                if (row > 0) {
                    row--;
                }
                break;
            case 0x4D:                                     /* cursor down */
                if (row < SEL_ROWS - 1) {
                    row++;
                }
                break;
            case 0x4E:                                     /* cursor right */
                if (col < SEL_COLS - 1) {
                    col++;
                }
                break;
            case 0x4F:                                     /* cursor left */
                if (col > 0) {
                    col--;
                }
                break;
            case 0x44:                                     /* return */
            case 0x43:                                     /* enter */
            case 0x40:                                     /* space */
                spike_sel_choose(hot);
                continue;
            case 0x45:                                     /* esc */
                spike_sel_close();
                continue;
            default:
                continue;
            }
            hot = row * SEL_COLS + col;
            if (hot != g_sel.hot) {
                g_sel.hot = hot;
                spike_sel_paint();
            }
        }
    }
}

/*
 * What every snap made by a key has to do next. A hotkey or a choice
 * from the palette changes the snapped set exactly as a drag does, so
 * the divider has to be re-checked here too - forgetting this is why
 * the handle appeared after drags but never after a hotkey.
 */
static void spike_after_snap(LONG rc)
{
#ifndef __AROS__
    /* Intuition queues the box change. As after a dragged snap, let
     * it land before testing the pair against its live geometry.
     * AROS waits for its repaint inside the library instead. */
    if (rc == ES_OK) {
        Delay(10L);
    }
#endif
    spike_divider_sync();
    if (!g_drag_active) {
        spike_log_flush();    /* the ARexx port can ask during a drag */
    }
    if (rc != ES_OK) {
        spike_out("edgesnap: hotkey refused (%ld)\n", (long)rc);
    }
}

static void spike_handle_hotkey(LONG id)
{
    struct Window *win;
    LONG rc = ES_OK;

    if (id == HK_PREFS) {
        spike_open_prefs();
        return;
    }
    if (id == HK_SELECT) {
        if (g_selector != NULL) {
            spike_sel_close();
        } else {
            spike_sel_open();
        }
        return;
    }
    if (id == HK_FRAME) {
        /*
         * Diagnostic: the preview frame with no drag in flight. Shows
         * here and not during a drag: the drag hides it (locked layers,
         * an outline redrawn over it). Shows nowhere: the drawing is at
         * fault. Reported from AROS, where the frame was never seen.
         */
        struct Screen *ps = LockPubScreen(NULL);
        ESRect box;

        box.x = 120;
        box.y = 120;
        box.w = 400;
        box.h = 300;
        if (ps != NULL) {
            spike_preview_show(ps, &box);
            spike_log_flush();
            Delay(60L);
            spike_preview_hide();
            UnlockPubScreen(NULL, ps);
        }
        return;
    }
    if (id == HK_DUMP) {
        spike_dump_windows();
        return;
    }
    win = spike_active_window();
    if (win == NULL) {
        spike_out("edgesnap: no active window\n");
        return;
    }
    switch (id) {
    case HK_SNAP_LEFT:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_LEFT);
        break;
    case HK_SNAP_RIGHT:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_RIGHT);
        break;
    case HK_SNAP_MAX:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_MAX);
        break;
    case HK_TOPLEFT:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_TOP_LEFT);
        break;
    case HK_TOPRIGHT:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_TOP_RIGHT);
        break;
    case HK_BOTTOMLEFT:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_BOTTOM_LEFT);
        break;
    case HK_BOTTOMRIGHT:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_BOTTOM_RIGHT);
        break;
    case HK_CENTRE:
        rc = ES_CALL(ESnap_SnapWindow)(win, ES_ZONE_CENTRE);
        break;
    case HK_RESTORE:
        rc = ES_CALL(ESnap_UnsnapWindow)(win);
        break;
    default:
        return;
    }
    spike_after_snap(rc);
}

static void spike_close_libs(void)
{
#ifdef ES_PREVIEW_XOR
    if (CyberGfxBase != NULL) {
        CloseLibrary(CyberGfxBase);
        CyberGfxBase = NULL;
    }
#endif
#ifdef __amigaos4__
    if (ICommodities != NULL) {
        DropInterface((struct Interface *)ICommodities);
        ICommodities = NULL;
    }
    if (IGraphics != NULL) {
        DropInterface((struct Interface *)IGraphics);
        IGraphics = NULL;
    }
    if (IIntuition != NULL) {
        DropInterface((struct Interface *)IIntuition);
        IIntuition = NULL;
    }
#endif
    if (CxBase != NULL) {
        CloseLibrary(CxBase);
        CxBase = NULL;
    }
    if (GfxBase != NULL) {
        CloseLibrary((struct Library *)GfxBase);
        GfxBase = NULL;
    }
    if (IntuitionBase != NULL) {
        CloseLibrary((struct Library *)IntuitionBase);
        IntuitionBase = NULL;
    }
}

static int spike_open_libs(void)
{
    IntuitionBase = (void *)OpenLibrary("intuition.library", 36);
    GfxBase = (void *)OpenLibrary("graphics.library", 36);
#ifdef ES_PREVIEW_XOR
    CyberGfxBase = OpenLibrary("cybergraphics.library", 41);
    if (CyberGfxBase == NULL) {
        return 0;
    }
#endif
    CxBase = OpenLibrary("commodities.library", 37);
    if (IntuitionBase == NULL || GfxBase == NULL || CxBase == NULL) {
        spike_close_libs();
        return 0;
    }
#ifdef __amigaos4__
    IIntuition = (struct IntuitionIFace *)
        GetInterface((struct Library *)IntuitionBase, "main", 1, NULL);
    IGraphics = (struct GraphicsIFace *)
        GetInterface((struct Library *)GfxBase, "main", 1, NULL);
    ICommodities = (struct CommoditiesIFace *)
        GetInterface(CxBase, "main", 1, NULL);
    if (IIntuition == NULL || IGraphics == NULL || ICommodities == NULL) {
        spike_close_libs();
        return 0;
    }
#endif
    return 1;
}

/* ------------------------------------------------- Exchange's switch */

/*
 * Exchange's Disable and Enable, and the ARexx port's: the broker stops
 * or starts taking input, and the library's engine with it. A drag in
 * flight when it stops is finished off, so nothing is left drawn.
 */
static void spike_set_enabled(int on)
{
    if (g_broker == NULL) {
        return;
    }
    if (on) {
        ActivateCxObj(g_broker, 1L);
        ES_CALL(ESnap_Enable)(TRUE);
    } else {
        struct ESnapReport r;

        ActivateCxObj(g_broker, 0L);
        ES_CALL(ESnap_Enable)(FALSE);
        ES_CALL(ESnap_ResetInput)(&r);
        spike_apply_report(&r);
        spike_log_flush();
    }
}

/* ------------------------------------------------------- ARexx port */

/*
 * The port is called EDGESNAP. A script, a button in a dock or a file
 * manager, or a Shell line with rx can ask for what the hotkeys do:
 *
 *   SNAP ZONE/A,TITLE/K   LEFT RIGHT MAXIMIZE TOPLEFT TOPRIGHT
 *                         BOTTOMLEFT BOTTOMRIGHT CENTRE
 *   RESTORE TITLE/K       put the window back where it was
 *   QUERY TITLE/K         RESULT: where it is snapped, NONE if nowhere
 *   SELECT                the selector, under the pointer
 *   PREFS                 the preferences window
 *   ENABLE, DISABLE       what Exchange's buttons do
 *   VERSION, HELP         RESULT: what runs, and what it understands
 *   QUIT                  stop EdgeSnap
 *
 * Without TITLE a command acts on the active window, which is the
 * Shell's own when the line comes from a Shell: TITLE is an AmigaDOS
 * pattern matched against the window titles without regard to case,
 * screens from the front, and the first window that matches is taken.
 * Nothing new happens here: every command goes through the calls the
 * hotkeys use, and the library checks the window as it does for them.
 *
 * Return codes as ARexx has them: 0 done, 5 refused (by the library, or
 * no window to act on), 10 a command or an argument this port does not
 * know. The secondary result stays 0: ARexx shows a script nothing of
 * it, and AROS One's interpreter read it like a string (its RC came
 * back holding RESULT's text), so a number there is a risk for nothing.
 */
#define ES_REXX_PORT "EDGESNAP"
#define ES_REXX_LINE 256

#ifdef __AROS__
typedef SIPTR ESRexxArg;                 /* what ReadArgs fills there */
#define ES_RX_RESULT2(v) ((IPTR)(v))
#else
typedef LONG ESRexxArg;
#define ES_RX_RESULT2(v) ((LONG)(v))
#endif

static struct MsgPort *g_rexx_port;

static void spike_rexx_libs_close(void)
{
#ifdef __amigaos4__
    if (IRexxSys != NULL) {
        DropInterface((struct Interface *)IRexxSys);
        IRexxSys = NULL;
    }
#endif
    if (RexxSysBase != NULL) {
        CloseLibrary(RexxSysBase);
        RexxSysBase = NULL;
    }
}

/* 1 when the port is up. Without rexxsyslib.library there is no port,
 * and nothing else changes. */
static int spike_rexx_open(void)
{
    struct MsgPort *port;
    int added = 0;

    RexxSysBase = OpenLibrary("rexxsyslib.library", 36);
    if (RexxSysBase == NULL) {
        return 0;
    }
#ifdef __amigaos4__
    IRexxSys = (struct RexxSysIFace *)GetInterface(RexxSysBase, "main", 1,
                                                   NULL);
    if (IRexxSys == NULL) {
        spike_rexx_libs_close();
        return 0;
    }
#endif
    port = CreateMsgPort();
    if (port == NULL) {
        spike_rexx_libs_close();
        return 0;
    }
    port->mp_Node.ln_Name = (void *)ES_REXX_PORT;
    port->mp_Node.ln_Pri = 0;
    /* Looked for and added under one Forbid, or two could both add it. */
    Forbid();
    if (FindPort((STRPTR)ES_REXX_PORT) == NULL) {
        AddPort(port);
        added = 1;
    }
    Permit();
    if (!added) {
        DeleteMsgPort(port);
        spike_rexx_libs_close();
        spike_out("edgesnap: the ARexx port " ES_REXX_PORT " is taken\n");
        return 0;
    }
    g_rexx_port = port;
    return 1;
}

static void spike_rexx_close(void)
{
    struct Message *msg;

    if (g_rexx_port != NULL) {
        RemPort(g_rexx_port);
        /* Whatever came in before the port went is answered, not lost:
         * a script waits for its reply. */
        while ((msg = GetMsg(g_rexx_port)) != NULL) {
            if (IsRexxMsg((struct RexxMsg *)msg) ||
                msg->mn_Length >= (UWORD)sizeof(struct RexxMsg)) {
                ((struct RexxMsg *)msg)->rm_Result1 = RC_FATAL;
                ((struct RexxMsg *)msg)->rm_Result2 = 0;
            }
            ReplyMsg(msg);
        }
        DeleteMsgPort(g_rexx_port);
        g_rexx_port = NULL;
    }
    spike_rexx_libs_close();
}

static const struct {
    const char *word;
    ULONG zone;
} rexx_zones[] = {
    { "LEFT", ES_ZONE_LEFT },
    { "RIGHT", ES_ZONE_RIGHT },
    { "MAXIMIZE", ES_ZONE_MAX },
    { "MAXIMISE", ES_ZONE_MAX },
    { "MAX", ES_ZONE_MAX },
    { "TOPLEFT", ES_ZONE_TOP_LEFT },
    { "TOPRIGHT", ES_ZONE_TOP_RIGHT },
    { "BOTTOMLEFT", ES_ZONE_BOTTOM_LEFT },
    { "BOTTOMRIGHT", ES_ZONE_BOTTOM_RIGHT },
    { "CENTRE", ES_ZONE_CENTRE },
    { "CENTER", ES_ZONE_CENTRE }
};

#define REXX_ZONE_WORDS ((int)(sizeof(rexx_zones) / sizeof(rexx_zones[0])))

/* What QUERY answers: the first word of each zone above, NONE for no
 * zone, and PLACED for a rectangle a client chose (ES_ZONE_RECT). */
static const char *spike_rexx_zone_word(ULONG zone)
{
    int i;

    if (zone == ES_ZONE_RECT) {
        return "PLACED";
    }
    for (i = 0; i < REXX_ZONE_WORDS; i++) {
        if (rexx_zones[i].zone == zone) {
            return rexx_zones[i].word;
        }
    }
    return "NONE";
}

/*
 * The window a command names: the active one, or with a TITLE pattern
 * the first window that matches, screens from the front and on each
 * screen the most recently opened first. It is found under LockIBase
 * and used after it, as the active window is for a hotkey: the library
 * checks it on every call and answers ES_ERR_STALE for one that went.
 */
static struct Window *spike_rexx_window(const char *pattern, int *bad)
{
    char tok[2 * ES_REXX_LINE + 2];
    struct Screen *scr;
    struct Window *w;
    struct Window *found = NULL;
    ULONG ilock;

    *bad = 0;
    if (pattern == NULL) {
        return spike_active_window();
    }
    if (ParsePatternNoCase((STRPTR)pattern, (void *)tok,
                           (LONG)sizeof(tok)) < 0) {
        *bad = 1;
        return NULL;
    }
    ilock = LockIBase(0);
    for (scr = ES_IBASE->FirstScreen; scr != NULL && found == NULL;
         scr = scr->NextScreen) {
        for (w = scr->FirstWindow; w != NULL; w = w->NextWindow) {
            if (w->Title != NULL &&
                MatchPatternNoCase((STRPTR)tok, (STRPTR)w->Title)) {
                found = w;
                break;
            }
        }
    }
    UnlockIBase(ilock);
    return found;
}

/*
 * The arguments after the command word, read with the command's
 * template exactly as a Shell command reads its own: ReadArgs wants
 * the line to end in a newline. NULL for arguments that do not fit.
 */
static struct RDArgs *spike_rexx_args(const char *rest, const char *tmpl,
                                      ESRexxArg *array, char *buf, int size)
{
    struct RDArgs *rda;
    int n = 0;

    while (rest[n] != '\0' && n < size - 2) {
        buf[n] = rest[n];
        n++;
    }
    if (rest[n] != '\0') {
        return NULL;
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    rda = (struct RDArgs *)AllocDosObject(DOS_RDARGS, NULL);
    if (rda == NULL) {
        return NULL;
    }
    rda->RDA_Source.CS_Buffer = (void *)buf;
    rda->RDA_Source.CS_Length = n;
    rda->RDA_Source.CS_CurChr = 0;
    rda->RDA_Flags |= RDAF_NOPROMPT;
    if (ReadArgs((STRPTR)tmpl, array, rda) == NULL) {
        FreeDosObject(DOS_RDARGS, rda);
        return NULL;
    }
    return rda;
}

static void spike_rexx_args_free(struct RDArgs *rda)
{
    FreeArgs(rda);
    FreeDosObject(DOS_RDARGS, rda);
}

/* Nothing but blanks left after the command word? */
static int spike_rexx_no_args(const char *rest)
{
    while (*rest == ' ' || *rest == '\t') {
        rest++;
    }
    return *rest == '\0';
}

/*
 * One command. Returns its RC; `result` gets the text of a RESULT, and
 * `quit` is set by QUIT.
 */
static LONG spike_rexx_command(const char *line, char *result, int size,
                               int *quit)
{
    char word[16];
    char buf[ES_REXX_LINE + 2];
    ESRexxArg args[2];
    struct RDArgs *rda;
    struct Window *win;
    int bad;
    int n = 0;
    LONG rc;

    while (*line == ' ' || *line == '\t') {
        line++;
    }
    while (*line != '\0' && *line != ' ' && *line != '\t' &&
           n < (int)sizeof(word) - 1) {
        word[n++] = *line++;
    }
    word[n] = '\0';
    if (*line != '\0' && *line != ' ' && *line != '\t') {
        return RC_ERROR;                 /* no command is that long */
    }

    if (spike_arg_is(word, "SNAP") || spike_arg_is(word, "RESTORE") ||
        spike_arg_is(word, "QUERY")) {
        int snap = spike_arg_is(word, "SNAP");
        ULONG zone = ES_ZONE_NONE;

        args[0] = 0;
        args[1] = 0;
        rda = spike_rexx_args(line, snap ? "ZONE/A,TITLE/K" : "TITLE/K",
                              args, buf, (int)sizeof(buf));
        if (rda == NULL) {
            return RC_ERROR;
        }
        if (snap) {
            int i;

            for (i = 0; i < REXX_ZONE_WORDS; i++) {
                if (spike_arg_is((const char *)args[0], rexx_zones[i].word)) {
                    zone = rexx_zones[i].zone;
                    break;
                }
            }
            if (i == REXX_ZONE_WORDS) {
                spike_rexx_args_free(rda);
                return RC_ERROR;
            }
        }
        win = spike_rexx_window((const char *)(snap ? args[1] : args[0]),
                                &bad);
        spike_rexx_args_free(rda);
        if (bad) {
            return RC_ERROR;
        }
        if (win == NULL) {
            return RC_WARN;
        }
        if (snap) {
            rc = ES_CALL(ESnap_SnapWindow)(win, zone);
        } else if (spike_arg_is(word, "RESTORE")) {
            rc = ES_CALL(ESnap_UnsnapWindow)(win);
        } else {
            rc = ES_CALL(ESnap_QueryWindow)(win, &zone);
            if (rc == ES_OK) {
                strncpy(result, spike_rexx_zone_word(zone),
                        (size_t)(size - 1));
                result[size - 1] = '\0';
                return RC_OK;           /* a question moves nothing */
            }
        }
        if (rc != ES_OK) {
            return RC_WARN;
        }
        spike_after_snap(rc);
        return RC_OK;
    }
    if (!spike_rexx_no_args(line)) {
        return RC_ERROR;                 /* the rest take no arguments */
    }
    if (spike_arg_is(word, "SELECT")) {
        if (g_selector == NULL) {
            spike_sel_open();
        }
        return RC_OK;
    }
    if (spike_arg_is(word, "PREFS")) {
        spike_open_prefs();
        return RC_OK;
    }
    if (spike_arg_is(word, "ENABLE") || spike_arg_is(word, "DISABLE")) {
        spike_set_enabled(spike_arg_is(word, "ENABLE"));
        return RC_OK;
    }
    if (spike_arg_is(word, "VERSION")) {
        char text[64];

        sprintf(text, "EdgeSnap %s library %ld.%ld", ES_VERSION,
                (long)ES_LIB_VER,
                (long)ES_LIB_REV);
        strncpy(result, text, (size_t)(size - 1));
        result[size - 1] = '\0';
        return RC_OK;
    }
    if (spike_arg_is(word, "HELP")) {
        strncpy(result, "SNAP RESTORE QUERY SELECT PREFS ENABLE DISABLE "
                        "VERSION HELP QUIT", (size_t)(size - 1));
        result[size - 1] = '\0';
        return RC_OK;
    }
    if (spike_arg_is(word, "QUIT")) {
        *quit = 1;
        return RC_OK;
    }
    return RC_ERROR;
}

/*
 * Is this an ARexx command? rexxsyslib's IsRexxMsg() should say, but
 * MorphOS's own rexxsyslib (50.x, a reimplementation that has no
 * interpreter) leaves the name IsRexxMsg() looks for empty in what its
 * CreateRexxMsg() makes (ln_Name NULL, mn_Length 128: VM, 2026-10-20),
 * so a message as long as a RexxMsg, whose action is a command and
 * which carries the command line, counts as one too. The port is named
 * for ARexx; nothing else sends to it.
 */
static int spike_rexx_is_command(struct RexxMsg *rm)
{
    if (!IsRexxMsg(rm) &&
        rm->rm_Node.mn_Length < (UWORD)sizeof(struct RexxMsg)) {
        return 0;
    }
    return (rm->rm_Action & RXCODEMASK) == RXCOMM && rm->rm_Args[0] != 0;
}

/* Everything waiting at the port. Returns 1 when QUIT came. */
static int spike_rexx_events(void)
{
    struct RexxMsg *rm;
    int quit = 0;

    while ((rm = (struct RexxMsg *)GetMsg(g_rexx_port)) != NULL) {
        char result[ES_REXX_LINE];
        LONG rc;

        result[0] = '\0';
        if (!spike_rexx_is_command(rm)) {
            /* Only a message as long as a RexxMsg has the fields below:
             * a shorter one is answered untouched. */
            if (IsRexxMsg(rm) ||
                rm->rm_Node.mn_Length >= (UWORD)sizeof(struct RexxMsg)) {
                spike_log("edgesnap: ARexx port: not a command (action "
                          "%08lx)\n", (unsigned long)rm->rm_Action);
                rm->rm_Result1 = RC_ERROR;   /* a function call, say */
                rm->rm_Result2 = 0;
            }
            ReplyMsg((struct Message *)rm);
            continue;
        }
        rc = spike_rexx_command((const char *)rm->rm_Args[0], result,
                                (int)sizeof(result), &quit);
        rm->rm_Result1 = rc;
        rm->rm_Result2 = 0;
        /* A RESULT only for a script that asked (OPTIONS RESULTS), as
         * an argstring it then owns. */
        if (rc == RC_OK && result[0] != '\0' &&
            (rm->rm_Action & RXFF_RESULT) != 0) {
            rm->rm_Result2 = ES_RX_RESULT2(
                CreateArgstring((STRPTR)result, (ULONG)strlen(result)));
        }
        ReplyMsg((struct Message *)rm);
        /* Not while a drag is in flight: writing to a console that is
         * being dragged blocks until the release (see spike_log). */
        if (!g_drag_active) {
            spike_log_flush();
        }
    }
    return quit;
}

int main(int argc, char **argv)
{
    struct MsgPort *port = NULL;
    CxObj *broker = NULL;
    CxObj *custom;
    struct NewBroker nb;
    LONG broker_err = 0;
    BYTE engine_sig = -1;
    BYTE prefs_sig = -1;
    struct NotifyRequest prefs_notify;
    int prefs_watched = 0;
    ULONG port_mask, engine_mask, prefs_mask = 0UL, rexx_mask = 0UL;
    int running = 1;
    int rc = RETURN_FAIL;

    (void)es_stack_cookie;
    (void)es_version_cookie;
#ifdef ES_PREFS_BUILTIN
    if (eso_is_command(argc, argv)) {
        return eso_command(argc, argv);
    }
#endif
    spike_config_load(argc, argv);

    if (!spike_open_libs()) {
        spike_out("edgesnap: need intuition/graphics.library 36 and "
               "commodities.library 37\n");
        return RETURN_FAIL;
    }
    /* Exchange's line and the requesters in the user's language. */
    es_locale_open();

#if defined(ES_QUIT_BROKER)
    if (g_quit_mode) {
        /* 0 when the broker was found and told; negative when there is
         * no broker by that name (or, never for us, no port or memory). */
        if ((LONG)BrokerCommand((STRPTR)"EdgeSnap", CXCMD_KILL) == 0) {
            spike_out("edgesnap: asked the running EdgeSnap to quit\n");
        } else {
            spike_out("edgesnap: EdgeSnap was not running\n");
        }
        rc = RETURN_OK;
        goto out;
    }
#endif

    port = CreateMsgPort();
    if (port == NULL) {
        goto out;
    }
    engine_sig = AllocSignal(-1);
    if (engine_sig == -1) {
        goto out;
    }
    prefs_sig = AllocSignal(-1);
    if (prefs_sig != -1) {
        memset(&prefs_notify, 0, sizeof(prefs_notify));
        prefs_notify.nr_Name = (STRPTR)ES_PREFS_ENV;
        prefs_notify.nr_Flags = NRF_SEND_SIGNAL;
        prefs_notify.nr_stuff.nr_Signal.nr_Task = FindTask(NULL);
        prefs_notify.nr_stuff.nr_Signal.nr_SignalNum = (UBYTE)prefs_sig;
        if (StartNotify(&prefs_notify)) {
            prefs_watched = 1;
            prefs_mask = 1UL << prefs_sig;
        }
    }

    memset(&nb, 0, sizeof(nb));
    nb.nb_Version = NB_VERSION;
    nb.nb_Name = (STRPTR)"EdgeSnap";
    nb.nb_Title = (STRPTR)"EdgeSnap " ES_VERSION " by Michele Dipace";
    /* Commodities keeps at most 39 characters of it (CBD_DESCRLEN), in
     * every language: scripts/catalog.py check measures them. */
    nb.nb_Descr = (STRPTR)ES_T("Drag windows to the edges to tile them");
    nb.nb_Unique = NBU_UNIQUE | NBU_NOTIFY;
    nb.nb_Flags = COF_SHOW_HIDE;
    nb.nb_Pri = (BYTE)g_cx_pri;
    nb.nb_Port = port;

#if !defined(ES_QUIT_BROKER)
    if (g_quit_mode) {
        /* The note has to be in place before we knock. */
        SetVar((STRPTR)ES_QUIT_VAR, (STRPTR)"1", -1, GVF_GLOBAL_ONLY);
    }

    broker = CxBroker(&nb, &broker_err);

    if (g_quit_mode) {
        /*
         * QUIT does its work by the act of registering: NBU_UNIQUE tells
         * commodities.library to refuse us, and NBU_NOTIFY makes it tell
         * the instance that got there first - which stops. So there is
         * nothing to do here but report which of the two happened, and
         * leave nothing of our own behind.
         */
        if (broker == NULL && broker_err == CBERR_DUP) {
            Delay(25L); /* half a second: let it read the note */
            spike_out("edgesnap: asked the running EdgeSnap to quit\n");
        } else {
            spike_out("edgesnap: EdgeSnap was not running\n");
        }
        /* Never leave the note lying about: a stale one would turn the
         * next accidental double-start into a shutdown. */
        DeleteVar((STRPTR)ES_QUIT_VAR, GVF_GLOBAL_ONLY);
        rc = RETURN_OK;
        goto out;
    }
#else
    broker = CxBroker(&nb, &broker_err);
#endif

    if (broker == NULL) {
        if (broker_err != CBERR_DUP) {
            spike_fatal(ES_N("EdgeSnap could not register itself with "
                             "Commodities.\n\nIt will not run. Exchange "
                             "and commodities.library are what it needs."));
        } else {
            spike_out("edgesnap: CxBroker failed (%ld) - already "
                      "running\n", (long)broker_err);
        }
        /*
         * Finding ourselves already running is the intended outcome of
         * a second launch, not a failure - and returning one made every
         * boot of a machine with two start lines put up an "EdgeSnap
         * failed with code 20" window across the screen.
         */
        if (broker_err == CBERR_DUP) {
            rc = RETURN_OK;
        }
        goto out;
    }

    g_broker = broker;
    custom = CxCustom(ES_CX_ACTION, 0);
    AttachCxObj(broker, custom);
    if (custom == NULL || CxObjError(broker) != 0) {
        spike_out("edgesnap: could not build the commodity tree\n");
        goto out;
    }
    g_hotkey_port = port;
    spike_hotkeys_rebuild();

    g_shared.engine_task = FindTask(NULL);
    g_shared.engine_sigmask = 1UL << engine_sig;
    g_shared.armed = 1;
    if (!spike_open_edgesnap()) {
        goto out;
    }
    spike_push_config();
    spike_publish_ignored();

    /* The accent colour, before any drag can ask for one. */
    if (!spike_accent_init()) {
        spike_out("edgesnap: no public screen, nothing will be drawn\n");
    }
#if defined(ES_PREVIEW_PIXELS) || defined(ES_PREVIEW_XOR)
    if (!spike_pf_init()) {
        spike_out("edgesnap: no public screen, no preview frame\n");
    }
#endif

    ActivateCxObj(broker, 1L);

    spike_out("EdgeSnap " ES_VERSION " (build " __DATE__ " " __TIME__ ") "
           "running (commodity \"EdgeSnap\").\n");
    spike_out("  Copyright (c) 2026 Michele Dipace "
           "<michele.dipace@kaffeine.net>, MIT license.\n");
    spike_out("  drag a window's title bar until the pointer touches a\n");
    spike_out("  screen edge or corner, then release.\n");
    spike_hotkeys_print();
    spike_out("  quit: Ctrl-C here, or remove it from Exchange.\n");
    /* The centre is a zone the library learned in 2.9. An older one in
     * LIBS: answers BAD_ARGS, and the width cycle taught us that a
     * refusal nobody explains costs an evening. */
    if (ES_LIB_REV < 9) {
        spike_out("edgesnap: the library in LIBS: is older than 2.9, "
                  "so %s (centre) will be refused.\n",
                  g_keys.key[ES_HK_CENTRE][0] != '\0' ?
                  g_keys.key[ES_HK_CENTRE] : "none");
    }
    /* PUSHPX reaches the engine from 2.26; an older library keeps 24 */
    if (ES_LIB_REV < 26 && g_cfg.engine.push_px != 24) {
        spike_out("edgesnap: the library in LIBS: is older than 2.26, "
                  "so PUSHPX=%d is ignored and the push stays 24 px.\n",
                  g_cfg.engine.push_px);
    }
    spike_out("edgesnap: prefs: zones %04x, edge %d px, corner %s, "
           "drag %d px, push %d px,\n", (unsigned)g_cfg.engine.zones_mask,
           g_cfg.engine.edge_px, spike_corner_words(),
           g_cfg.engine.drag_min_px, g_cfg.engine.push_px);
    spike_out("edgesnap:        preview %s, panel detect %s (margin %d), "
           "bypass %s,\n", g_cfg.preview ? "on" : "off",
           g_cfg.panel_detect ? "on" : "off", g_cfg.panel_margin,
           g_cfg.bypass_qual == ES_QUAL_ALT ? "alt" :
           g_cfg.bypass_qual == ES_QUAL_CTRL ? "ctrl" :
           g_cfg.bypass_qual == ES_QUAL_SHIFT ? "shift" : "none");
    spike_out("edgesnap:        margins l%d t%d r%d b%d, width cycle %s, "
           "glide %s,\n", g_cfg.margin.l, g_cfg.margin.t,
           g_cfg.margin.r, g_cfg.margin.b,
           g_cfg.cycle_sizes ? "on" : "off",
           g_cfg.animate ? "on" : "off");
    spike_out("edgesnap:        drag restore %s\n",
           g_cfg.drag_restore ? "on" : "off");
    spike_out("edgesnap:        (file: " ES_PREFS_ENV ")\n");
    if (g_cx_pri != ES_CX_PRI_DEFAULT) {
        spike_out("edgesnap: commodity priority %d (CX_PRIORITY)\n",
                  g_cx_pri);
    }
    if (spike_rexx_open()) {
        rexx_mask = 1UL << g_rexx_port->mp_SigBit;
        spike_out("edgesnap: ARexx port " ES_REXX_PORT "\n");
    } else {
        spike_out("edgesnap: no ARexx port (rexxsyslib.library)\n");
    }
    spike_dump_windows();
    if (g_cx_popup) {
        spike_open_prefs();
    }

    port_mask = 1UL << port->mp_SigBit;
    engine_mask = g_shared.engine_sigmask;

    while (running) {
        /* The divider handle comes and goes with the snapped pairs, so
         * its port joins the wait mask fresh on every round. */
        ULONG div_mask = (g_divider != NULL) ?
            (1UL << g_divider->UserPort->mp_SigBit) : 0UL;
        ULONG sel_mask = (g_selector != NULL) ?
            (1UL << g_selector->UserPort->mp_SigBit) : 0UL;
        ULONG sigs = Wait(port_mask | engine_mask | div_mask | sel_mask |
                          prefs_mask | rexx_mask | SIGBREAKF_CTRL_C);

        if (sel_mask != 0 && (sigs & sel_mask) != 0) {
            spike_sel_events();
        }

        if (rexx_mask != 0UL && (sigs & rexx_mask) != 0) {
            if (spike_rexx_events()) {
                spike_out("edgesnap: asked to quit by ARexx\n");
                running = 0;
            }
        }

        if (prefs_mask != 0UL && (sigs & prefs_mask) != 0) {
            spike_config_reload();
        }

        if (div_mask != 0 && (sigs & div_mask) != 0) {
            spike_divider_events();
        }

        if (sigs & port_mask) {
            CxMsg *msg;
            while ((msg = (CxMsg *)GetMsg(port)) != NULL) {
                ULONG type = CxMsgType(msg);
                LONG id = CxMsgID(msg);
                ReplyMsg((struct Message *)msg);
                if (type == CXM_IEVENT) {
                    spike_handle_hotkey(id);
                } else if (type == CXM_COMMAND) {
                    switch (id) {
                    case CXCMD_KILL:
                        running = 0;
                        break;
                    case CXCMD_UNIQUE:
                        /* Another instance tried to start. Only "QUIT"
                         * means stop; a plain second launch just gets
                         * refused, and we carry on. */
#ifdef ES_PREFS_BUILTIN
                        /* QUIT comes as CXCMD_KILL here, so this is a
                         * second start: it shows the window. */
                        spike_open_prefs();
#elif !defined(ES_QUIT_BROKER)
                        if (spike_quit_requested()) {
                            spike_out("edgesnap: asked to quit\n");
                            running = 0;
                        }
#endif
                        break;
                    case CXCMD_APPEAR:
                        spike_open_prefs();
                        break;
                    case CXCMD_DISAPPEAR:
#ifdef ES_PREFS_BUILTIN
                        esw_hide();
#endif
                        /* elsewhere another program owns the window */
                        break;
                    case CXCMD_DISABLE:
                        spike_set_enabled(0);
                        break;
                    case CXCMD_ENABLE:
                        spike_set_enabled(1);
                        break;
                    default:
                        break;
                    }
                }
            }
        }
        if (sigs & engine_mask) {
            spike_engine_step();
        }
        if (sigs & SIGBREAKF_CTRL_C) {
            running = 0;
        }
    }

    rc = RETURN_OK;
    spike_log_flush();
    spike_out("edgesnap: shutting down\n");

out:
    /*
     * Shutdown protocol - the order is the whole point. Our CxCustom
     * action runs in input.device context and may be executing at this
     * very moment:
     *
     *   1. deactivate the broker, so no new event enters our tree;
     *   2. disarm the action and drop the task pointer WHILE WE ARE
     *      STILL ALIVE, so a call already in flight becomes a no-op
     *      and can never Signal a dying task;
     *   3. give that in-flight call time to return, because on OS4 the
     *      code containing it is unloaded when we exit;
     *   4. only then delete the objects and free everything.
     *
     * Skipping step 2 leaves a Signal() aimed at freed memory - the
     * classic way to wedge commodities for every later client, which
     * is what the restart hang looked like from the outside.
     * edgesnap.library inherits this protocol.
     *
     * The ARexx port goes first of all: what comes after takes away
     * what its commands use.
     */
    spike_rexx_close();
#ifdef ES_PREFS_BUILTIN
    esw_close();
#endif
    if (broker != NULL) {
        ActivateCxObj(broker, 0L);
    }
    g_shared.armed = 0;
    g_shared.engine_task = NULL;
    if (broker != NULL) {
        Delay(2L); /* ~40 ms: let any in-flight action return */
        DeleteCxObjAll(broker);
        g_broker = NULL;
    }
    spike_preview_hide();
#if defined(ES_PREVIEW_PIXELS) || defined(ES_PREVIEW_XOR)
    spike_sel_close();
    spike_pf_cleanup();
#endif
    spike_divider_close();
    spike_accent_free();
    spike_close_edgesnap();
    if (port != NULL) {
        CxMsg *msg;
        while ((msg = (CxMsg *)GetMsg(port)) != NULL) {
            ReplyMsg((struct Message *)msg);
        }
        DeleteMsgPort(port);
    }
    if (prefs_watched) {
        EndNotify(&prefs_notify);
    }
    if (prefs_sig != -1) {
        FreeSignal(prefs_sig);
    }
    if (engine_sig != -1) {
        FreeSignal(engine_sig);
    }
    es_locale_close();
    spike_close_libs();
    return rc;
}
