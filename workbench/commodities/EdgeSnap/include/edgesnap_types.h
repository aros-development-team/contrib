/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * edgesnap_types.h - portable public constants of the EdgeSnap API.
 *
 * DRAFT API v0 - NOT a frozen ABI. Values may still change until the
 * first public library release; after that, existing values are stable
 * forever and only additions are allowed.
 *
 * This header is pure C89 with no Amiga includes: it is shared verbatim
 * by the host-tested core, the platform library glue, and (through
 * edgesnap.h) third-party clients.
 */

#ifndef EDGESNAP_TYPES_H
#define EDGESNAP_TYPES_H

/*
 * API generation. A client opens the library with the generation it
 * needs, and an older library REFUSES to open - which is the only
 * thing standing between a new client and a jump into a vector that
 * does not exist. Learned the hard way on 2026-08-27: a commodity
 * built against generation 1 opened a generation-0 library and died
 * with an ISI at address 0.
 *
 *   0 - snap/unsnap/query/exclude/options/enable/capabilities
 *   1 - adds the frontend integration group (FeedInput, ResetInput,
 *       IgnoreWindows, QueryScreenArea)
 *   2 - adds the divider between snapped windows (QueryDivider,
 *       MoveDivider)
 *   2.3 - a seam is a LINE, not a pair: it may join more than two
 *       windows and a layout may hold several. QueryDividerAt ("what
 *       is under the pointer") appended. (This revision also changed
 *       MoveDivider's arguments in place, which was a mistake and
 *       lived only on the author's machines.)
 *   2.4 - MoveDivider back to its 2.2 arguments and meaning (the first
 *       seam); MoveDividerAt (move a NAMED seam) appended. A revision
 *       of its own so that copylib replaces a 2.3, and so that a
 *       client can tell the two apart: methods appended, never moved,
 *       never changed - the major version is the compatibility
 *       promise, and the revision says which appended vectors exist.
 *   2.5 - the first client beyond the commodity, a tiler, asked for
 *       the windows as the library sees them and for placement in an
 *       arbitrary rectangle: QueryWindows, QueryGeneration, PlaceWindow
 *       and PlaceWindowsA appended, and ES_ZONE_RECT for what they place.
 *   2.6 - window identity: every observed window gets a serial that is
 *       never reused; QueryWindowSerial and FindWindow appended, and
 *       ESnapWindowInfo.serial filled.
 *   2.7 - FeedMotion appended: the raw travel of the pointer, for a
 *       pointer pinned by a window that may not leave the screen.
 *   2.8 - no new vector, changed behaviour: asking SnapWindow for the
 *       side a window already occupies now walks a width cycle (half,
 *       two thirds, one third). A client that wants the old geometry
 *       every time passes the rectangle itself, through PlaceWindow.
 *       The revision moves so that a machine can be asked which
 *       library it is actually running.
 *   2.9 - one more zone, ES_ZONE_CENTRE: the window's own size in the
 *       middle of the usable area. No new vector, but SnapWindow now
 *       accepts a value an older library answers with BAD_ARGS, so the
 *       revision has to say which of the two is running.
 *   2.10 - client roles: RegisterClient and UnregisterClient appended.
 *       One client may own the interactive engine, any number may own
 *       the layout of their groups; Enable acts on the caller's role,
 *       and the engine's input is taken only from its owner. A caller
 *       that never registers keeps the 2.x behaviour it always had.
 *   2.11 - work areas: QueryWorkAreas appended. One area per screen for
 *       now, with an identity a client can keep: a public screen by its
 *       name, so the Workbench screen keeps its id across a screen-mode
 *       change; a private one by its address for as long as it is open.
 *       The monitor field is there for a screen that spans displays
 *       and reads 0 until the library can tell displays apart.
 *   2.12 - layout groups: CreateGroup, DeleteGroup, GroupAddWindow,
 *       GroupRemoveWindow and QueryGroupOf appended. A group is these
 *       windows, in this work area, owned by this client; a locked
 *       group keeps every other client, the commodity's drag included,
 *       off its windows, and the generation moves when a drag touches
 *       one. Groups die with the client that made them.
 *   2.13 - two settings the library can now be told about.
 *       ES_OPT_CycleSizes: the width cycle arrived in 2.8 but no tag
 *       carried it, so a frontend could not switch it off; now it can.
 *       ES_OPT_Animate: a snap and a restore reach their box in a few
 *       steps instead of one. Off by default, because every step asks
 *       the application to redraw itself, and only for snapping and
 *       putting back, since a client that places windows wants them
 *       placed, not shown moving.
 *   2.14 - the glide as the first real machine asked for it: fewer
 *       boxes, and each one waited for until Intuition has taken it,
 *       so a window that grows glides too instead of jumping.
 *   2.15 - the glide is on by default, having been judged on real
 *       hardware: ES_OPT_Animate FALSE turns it off.
 *   2.16 - QueryDividerAt, asked about a point on a seam, reports no
 *       seam when another window covers the seam there: it is not
 *       there to be grabbed. Asked from further away it still names
 *       the nearest seam, covered in places or not.
 *   2.17 - the first box of a glide is waited for longer, so the first
 *       snap after MorphOS has started glides too.
 *   2.19 - ES_OPT_CornerDiv takes 0 and 1, the corner only where the
 *       pointer is pushed into it, and 0 is the default: a quarter of
 *       the height at each end made half of every side edge a corner.
 *       With corners of no length the top edge is the screen's title
 *       bar, so a window that sits at the top is not in the maximize
 *       zone when it is dragged. An older library refuses 0 and 1,
 *       and every other tag of the same call with them: a client
 *       checks the revision before it sends them.
 *   2.20 - gaps and margins per group: SetGroupOptionsA appended, and
 *       ES_PF_CELL for PlaceWindow and PlaceWindowsA, which takes them
 *       off a cell of the group's layout (item 9 of the tiler's list in
 *       issue 2). An older library refuses the flag with BAD_ARGS.
 *   2.21 - the push against an edge that holds the pointer back counts
 *       under a real hand: a report without travel on an axis no
 *       longer starts that axis over, a drift along the other axis
 *       no longer adds up to a corner, and the zone no longer comes
 *       and goes at the wall. No vector changes.
 *   2.22 - a dock down a side edge is a dock whatever its length: one
 *       at least twice as tall as it is wide reserves its edge, so a
 *       short one no longer has windows snapped over it. The usable
 *       area of QueryScreenArea, the zones and ESWI_PANEL follow. No
 *       vector changes.
 *   2.23 - a panel kept behind the windows is a panel: backdrop windows
 *       are no longer refused before the shape is looked at, so an
 *       Ambient panel set to stay at the back reserves its edge. The
 *       desktop's own backdrop window covers the screen and still
 *       reserves nothing. No vector changes.
 *   2.24 - divider tokens per group: QueryDividers, MoveDividerT and
 *       QueryDividerWindows appended (item 6 of the tiler's list in
 *       issue 2). A seam between two windows of a group keeps the
 *       group's gap, as the header has said since 2.20, and where the
 *       gap is wider than the thickness asked for, its strip is the
 *       gap. The divider calls of 2.2 and 2.3 look at the front screen
 *       only, take in a group's windows placed without a registry slot,
 *       never report or move a seam of a group locked for the caller,
 *       and MoveDividerAt follows the seam QueryDividerAt last reported
 *       to the same task, or the one it last moved. A snapped window
 *       dragged by its title bar and let go outside every zone gets its
 *       size from before the snap back, under the pointer;
 *       ES_OPT_DragRestore (default TRUE) turns it off. No vector.
 *   2.25 - the fixes from the review of 2.24. Coordinates outside the
 *       signed 16 bits Intuition keeps are refused or clamped:
 *       QueryDividerAt reports no seam, MoveDivider and MoveDividerAt
 *       clamp the position, PlaceWindow answers BAD_ARGS and
 *       PlaceWindowsA does so per entry. A STALE answer to
 *       MoveDividerAt keeps the task's record, marked gone, so the
 *       calls that follow it answer STALE too. A drag that restores the
 *       old size is judged by the pointer's travel, and is recognised
 *       from the window following the pointer as well as from a press
 *       on the bar. A window that joins a group before its placement
 *       has landed gets the transit interval. No vector changes.
 *   2.26 - the push against an edge is a setting: ES_OPT_PushPx, 0 to
 *       200, 24 as before; 0 turns it off, and a window then snaps only
 *       when the pointer reaches the edge (GitHub issue 3). An older
 *       library ignores the tag and keeps 24. No vector changes.
 *   2.27 - exclusions belong to the window, by the identity of 2.6, and
 *       the engine retires the identity of every window that is gone
 *       with each input it is fed, so a window opened at a closed
 *       one's address no longer inherits its exclusion, group or seam
 *       token. A window opened in its place with nothing in between
 *       still can. No vector changes.
 *   2.28 - a window of a notification server (MagicBeacon on MorphOS,
 *       Ringhio on AmigaOS 4) is never a dock: a notification in a
 *       corner of the top edge had the shape of a short dock, and while
 *       it was on screen the usable area lost a band as deep as the
 *       notification. No vector changes.
 */
#define ES_API_VERSION       2
/* A client that uses a vector appended after 2.2 must check that the
 * library it opened is new enough to HAVE it: OpenLibrary() compares
 * the version only, and a 2.x too old for the call would send it into
 * a jump table entry that is not there. On MorphOS that is a 68k
 * illegal instruction at PC 0x4e, seen in the field on 2026-09-02. */
#define ES_LIB_MIN_REVISION  4

/* ------------------------------------------------------------- zones */

#define ES_ZONE_NONE         0
#define ES_ZONE_LEFT         1
#define ES_ZONE_RIGHT        2
#define ES_ZONE_TOP_LEFT     3
#define ES_ZONE_TOP_RIGHT    4
#define ES_ZONE_BOTTOM_LEFT  5
#define ES_ZONE_BOTTOM_RIGHT 6
#define ES_ZONE_MAX          7
#define ES_ZONE_RECT         8   /* placed in a rectangle by a client (2.5) */
#define ES_ZONE_CENTRE       9   /* its own size, in the middle (2.9)       */

/* Zone sets (which zones react to a drag) travel as a bit mask. The
 * mask names the zones a DRAG can reach, which is why ES_ZONE_RECT and
 * ES_ZONE_CENTRE have no bit in it: no edge leads to either. */
#define ES_ZONEBIT(z)        (1u << (z))
#define ES_ZONEMASK_ALL      0x00FEu   /* every zone but ES_ZONE_NONE */

/* ------------------------------------------------------------ errors */

/*
 * Every public entry point returns ES_OK or one negative ES_ERR_* code.
 * The distinctions matter and are part of the contract; what each code
 * means is in the --background-- autodoc of edgesnap.library, which
 * include/edgesnap.h holds (docs/autodocs/edgesnap.doc).
 */
#define ES_OK                0
#define ES_ERR_UNSUPPORTED  (-1)
#define ES_ERR_REJECTED     (-2)
#define ES_ERR_STALE        (-3)
#define ES_ERR_NOT_SNAPPED  (-4)
#define ES_ERR_CHANGED      (-5)
#define ES_ERR_NO_MEMORY    (-6)
#define ES_ERR_BAD_ARGS     (-7)
#define ES_ERR_IN_USE       (-8)   /* a role only one client may hold (2.10) */

/* ------------------------------------------------------ capabilities */

/*
 * Capability discovery: what this build/environment can actually do.
 * Clients must query instead of assuming; bits are added, never reused.
 */
#define ES_CAP_SNAP            0x0001UL
#define ES_CAP_RESTORE         0x0002UL
#define ES_CAP_DRAG_DETECT     0x0004UL
#define ES_CAP_PREVIEW_OUTLINE 0x0008UL
#define ES_CAP_PREVIEW_ALPHA   0x0010UL
#define ES_CAP_HOTKEYS         0x0020UL
#define ES_CAP_GUTTER          0x0040UL

#endif /* EDGESNAP_TYPES_H */
