/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * prefs_window.h - the preferences window inside the commodity.
 *
 * With ES_PREFS_BUILTIN (AROS) prefs/mui/edgesnap_prefs.c is not a
 * program but a part of EdgeSnap: Exchange's Show, the popkey, ARexx's
 * PREFS and a second start open the window, Exchange's Hide closes it.
 *
 * It runs in a process of its own. In the commodity's it would stop the
 * engine: a gadget that loses the focus is redrawn, and AROS holds the
 * layers from the press on a title bar to its release, so the very drag
 * that took the focus away was over before EdgeSnap saw any of it.
 * Zune is opened with the window and closed with it.
 *
 * The caller has intuition.library, commodities.library and the catalog
 * (es_locale_open) open, and keeps them open until esw_close(). All
 * three calls are for the commodity's own task. Quit, in the window's
 * menu, sends that task a Ctrl-C.
 */

#ifndef EDGESNAP_PREFS_WINDOW_H
#define EDGESNAP_PREFS_WINDOW_H

/* Open the window, or bring the open one to the front. 0: it could not. */
int esw_open(void);

/* Close it without saving, as Cancel does. */
void esw_hide(void);

/* The same, and wait until its process is gone: before the program ends. */
void esw_close(void);

#endif /* EDGESNAP_PREFS_WINDOW_H */
