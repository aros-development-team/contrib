/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * edgesnap_static.h - the public API as direct calls into the body.
 *
 * A frontend built with ES_STATIC_CORE links library/edgesnap_body.c
 * into itself and calls it directly, instead of opening
 * edgesnap.library. Same names, same arguments, same contract: the
 * commodity is written once as ES_CALL(ESnap_X)(...) and does not know
 * the difference. This is the first AROS milestone (a commodity that
 * works before an AROS library exists), and a live demonstration of
 * the point made in docs/DESIGN.md under "Why a library": the value is
 * in the portable core, the shared library is the shipping form.
 */

#ifndef EDGESNAP_STATIC_H
#define EDGESNAP_STATIC_H

#include "edgesnap_body.h"

/*
 * The revision of the body linked in: what a client of the library
 * would read from lib_Revision. Keep it with ES_LIB_REVISION in
 * library/os4 and library/morphos and the version line of
 * library/aros/edgesnap.conf.
 */
#define ES_STATIC_REVISION 28

#define ESnap_QueryCapabilities esb_query_capabilities
#define ESnap_SnapWindow        esb_snap_window
#define ESnap_UnsnapWindow      esb_unsnap_window
#define ESnap_QueryWindow       esb_query_window
#define ESnap_ExcludeWindow     esb_exclude_window
#define ESnap_SetOptionsA       esb_set_options
#define ESnap_Enable            esb_enable
#define ESnap_ResetInput        esb_input_reset
/* esb_input takes int counts; esb_ignore_windows returns void and takes int. */
#define ESnap_FeedInput(p, m, r, q, out) \
    esb_input((int)(p), (int)(m), (int)(r), (q), (out))
#define ESnap_IgnoreWindows(w, n) \
    (esb_ignore_windows((w), (int)(n)), (LONG)ES_OK)
#define ESnap_QueryScreenArea   esb_query_screen_area
#define ESnap_QueryDivider      esb_query_divider
#define ESnap_QueryDividerAt    esb_query_divider_at
#define ESnap_MoveDivider       esb_move_divider
#define ESnap_MoveDividerAt     esb_move_divider_at

#define ESnap_QueryWindows    esb_query_windows
#define ESnap_QueryGeneration esb_query_generation
#define ESnap_PlaceWindow     esb_place_window
#define ESnap_PlaceWindowsA   esb_place_windows

#define ESnap_QueryWindowSerial esb_query_window_serial
#define ESnap_FindWindow        esb_find_window
#define ESnap_FeedMotion        esb_feed_motion
#define ESnap_RegisterClient    esb_register_client
#define ESnap_UnregisterClient  esb_unregister_client
#define ESnap_QueryWorkAreas    esb_query_work_areas
#define ESnap_CreateGroup       esb_create_group
#define ESnap_DeleteGroup       esb_delete_group
#define ESnap_GroupAddWindow    esb_group_add_window
#define ESnap_GroupRemoveWindow esb_group_remove_window
#define ESnap_QueryGroupOf      esb_query_group_of
#define ESnap_SetGroupOptionsA  esb_set_group_options
#define ESnap_QueryDividers     esb_query_dividers
#define ESnap_MoveDividerT      esb_move_divider_t
#define ESnap_QueryDividerWindows esb_query_divider_windows

#endif /* EDGESNAP_STATIC_H */
