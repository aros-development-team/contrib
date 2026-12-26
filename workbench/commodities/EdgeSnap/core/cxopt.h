/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * cxopt.h - the commodity's own options, the ones that belong to
 * Commodities rather than to snapping.
 *
 * CX_PRIORITY is the broker's priority, the standard commodity tooltype
 * (Commodities ranks brokers by it: higher sees the input first). It is
 * read wherever the settings are read - the icon's tooltypes, Shell
 * arguments, the prefs file - but it is not a snapping setting: the
 * engine, the library and the preferences program never see it, which
 * is why it lives here and not in config.c. CX_POPUP, the other standard
 * one, says whether the preferences window opens when EdgeSnap starts.
 * Pure C89, host-tested.
 */

#ifndef EDGESNAP_CXOPT_H
#define EDGESNAP_CXOPT_H

/* The range Commodities gives a broker's priority (a BYTE). */
#define ES_CX_PRI_MIN  (-128)
#define ES_CX_PRI_MAX  127
#define ES_CX_PRI_DEFAULT 0

/*
 * Is line a CX_PRIORITY setting? The key is matched as config.c matches
 * its own (case, '_' and '-' ignored, so CX_PRIORITY, cxpriority and
 * Cx-Priority are the same), blanks around key and value are allowed,
 * and a trailing line terminator is ignored.
 *
 *   0  not a CX_PRIORITY line: hand it to es_prefs_line as before
 *   1  a CX_PRIORITY line with a valid value, stored in *pri
 *  -1  a CX_PRIORITY line whose value is not a whole number in
 *      ES_CX_PRI_MIN..ES_CX_PRI_MAX; *pri is left alone
 */
int es_cx_priority_line(const char *line, int *pri);

/*
 * The same for CX_POPUP: 0 not such a line, 1 with *popup set to 1 for
 * yes or 0 for no, -1 when the value is neither.
 */
int es_cx_popup_line(const char *line, int *popup);

#endif /* EDGESNAP_CXOPT_H */
