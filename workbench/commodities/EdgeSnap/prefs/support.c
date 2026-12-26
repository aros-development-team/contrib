/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * support.c - see support.h.
 */

#ifdef __amigaos4__
/* Call the system by name, as prefs_io.c does. */
#ifndef __USE_INLINE__
#define __USE_INLINE__
#endif
#endif

#include <stdio.h>
#include <string.h>

#include <exec/types.h>

#include "support.h"
#include "es_locale.h"
#include "edgesnap_version.h"

const char *esp_about_body(void)
{
    static char body[320];
    const char *licence = ES_T("MIT licence");

    if (strlen(licence) > 80) {
        licence = "MIT";
    }
    sprintf(body, "EdgeSnap %s (%s)\n(c) 2026 Michele Dipace, %s\n\n%s",
            ES_VERSION_LABEL, ES_VERSION_DATE, licence, ESP_REPO_URL);
    return body;
}
