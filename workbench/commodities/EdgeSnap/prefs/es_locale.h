/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * es_locale.h - EdgeSnap's texts in the user's language.
 *
 * A text is looked up by its English form: ES_T("Left") gives the
 * catalog's translation of "Left", or "Left" itself when there is no
 * catalog, no locale.library, or the catalog lacks it. The English form
 * is the key, so a text whose English changes is a new text, and an old
 * catalog never puts the old meaning on it.
 *
 * catalogs/edgesnap.cd lists every text; scripts/catalog.py makes it from
 * the sources (every ES_T("...") and the labels of the settings table in
 * core/config.c), writes prefs/es_strings.h from it, and turns each
 * catalogs/<language>.ct into Catalogs/<language>/edgesnap.catalog.
 *
 * The pointers handed out stay valid until es_locale_close(): MUI and
 * ReAction keep them, so close the catalog only after the window.
 */

#ifndef ES_LOCALE_H
#define ES_LOCALE_H

/* Opens locale.library and edgesnap.catalog in the user's language.
 * Nothing found is not an error: the texts stay English. */
void es_locale_open(void);
void es_locale_close(void);

/* The translation of an English text from the catalog description. */
const char *es_tr(const char *english);

#define ES_T(s) es_tr(s)

/* Marks a text for the catalog where no call can stand, in a static
 * table; the code that shows it passes it through ES_T() or es_tr(). */
#define ES_N(s) (s)

#endif /* ES_LOCALE_H */
