/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * prefsiff.h - the preferences file as an IFF FORM PREF, the shape AROS
 * gives its own preferences files.
 *
 * The settings themselves stay the KEY=VALUE lines of config.c: the
 * file is a FORM PREF holding the standard PRHD header and one private
 * ESNP chunk with those lines, so what a setting means and how it is
 * spelled is still decided in one place. A file that is not IFF is read
 * as plain lines, as before: the commented template the installer
 * offers, a file written by an editor or a script, and every file saved
 * by an earlier EdgeSnap.
 *
 * Only the AROS builds use it (ES_PREFS_IFF); AmigaOS 4 and MorphOS
 * keep the text file. Pure C89 with no system calls, host-tested.
 */

#ifndef EDGESNAP_PREFSIFF_H
#define EDGESNAP_PREFSIFF_H

/* FORM, size, PREF; PRHD, size, its 6 bytes; ESNP, size; a pad byte. */
#define ES_PREFS_IFF_OVERHEAD 35

/*
 * Wrap len bytes of settings text into a FORM PREF in out (size bytes).
 * Returns the length of the file, or -1 if it does not fit.
 */
int es_prefs_iff_wrap(const char *text, int len, char *out, int size);

/*
 * Find the settings text in the len bytes of a file just read.
 * A FORM PREF: returns its ESNP chunk and sets *textlen; NULL if the
 * FORM has no such chunk or is not a PREF (nothing to apply).
 * Anything else: returns buf itself with *textlen = len, the old text
 * file. A chunk cut short by the end of the file is taken as far as it
 * goes.
 */
const char *es_prefs_iff_text(const char *buf, int len, int *textlen);

#endif /* EDGESNAP_PREFSIFF_H */
