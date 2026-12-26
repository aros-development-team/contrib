/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * es_locale.c - see es_locale.h.
 *
 * locale.library is reached through a base of our own on every system,
 * not through the usual LocaleBase: the C libraries of AmigaOS 4 and
 * MorphOS have their own, and two of them would clash at link time.
 */

#include <string.h>

#include <exec/types.h>
#include <libraries/locale.h>

#if defined(__amigaos4__)
#include <proto/exec.h>
#include <proto/locale.h>
static struct Library *es_locale_base;
static struct LocaleIFace *es_ilocale;
#define ES_OPEN_CATALOG(tags) \
    es_ilocale->OpenCatalogA(NULL, (CONST_STRPTR)"edgesnap.catalog", tags)
#define ES_CLOSE_CATALOG(c) es_ilocale->CloseCatalog(c)
#define ES_TAG_DATA ULONG
#define ES_GET_STR(c, id, s) \
    ((const char *)es_ilocale->GetCatalogStr(c, (LONG)(id), (CONST_STRPTR)(s)))
#elif defined(__MORPHOS__)
#define LOCALE_BASE_NAME es_locale_base
#include <proto/exec.h>
#include <proto/locale.h>
static struct Library *es_locale_base;
#define ES_TAG_DATA ULONG
#define ES_OPEN_CATALOG(tags) \
    OpenCatalogA(NULL, (STRPTR)"edgesnap.catalog", tags)
#define ES_CLOSE_CATALOG(c) CloseCatalog(c)
#define ES_GET_STR(c, id, s) \
    ((const char *)GetCatalogStr(c, (LONG)(id), (STRPTR)(s)))
#else /* AROS */
#define __LOCALE_NOLIBBASE__
#define __LOCALE_LIBBASE es_locale_base
#include <proto/exec.h>
#include <proto/locale.h>
static struct LocaleBase *es_locale_base;
#define ES_TAG_DATA IPTR
#define ES_OPEN_CATALOG(tags) \
    OpenCatalogA(NULL, (CONST_STRPTR)"edgesnap.catalog", tags)
#define ES_CLOSE_CATALOG(c) CloseCatalog(c)
#define ES_GET_STR(c, id, s) \
    ((const char *)GetCatalogStr(c, (ULONG)(id), (CONST_STRPTR)(s)))
#endif

#include "es_locale.h"
#include "es_strings.h"

static struct Catalog *es_catalog;

void es_locale_open(void)
{
    struct TagItem tags[2];

    if (es_catalog != NULL) {
        return;
    }
#if defined(__amigaos4__)
    es_locale_base = IExec->OpenLibrary((CONST_STRPTR)"locale.library", 38);
    if (es_locale_base == NULL) {
        return;
    }
    es_ilocale = (struct LocaleIFace *)
        IExec->GetInterface(es_locale_base, (CONST_STRPTR)"main", 1, NULL);
    if (es_ilocale == NULL) {
        IExec->CloseLibrary(es_locale_base);
        es_locale_base = NULL;
        return;
    }
#elif defined(__MORPHOS__)
    es_locale_base = OpenLibrary((STRPTR)"locale.library", 38);
    if (es_locale_base == NULL) {
        return;
    }
#else
    es_locale_base = (struct LocaleBase *)
        OpenLibrary((CONST_STRPTR)"locale.library", 38);
    if (es_locale_base == NULL) {
        return;
    }
#endif
    /*
     * The texts built into the program are English, so a user whose
     * language is English gets no catalog lookup at all. No OC_Version:
     * a catalog older than the program still translates what it has,
     * and GetCatalogStr() gives the English of a text it lacks.
     */
    tags[0].ti_Tag = OC_BuiltInLanguage;
    tags[0].ti_Data = (ES_TAG_DATA)"english";
    tags[1].ti_Tag = TAG_DONE;
    tags[1].ti_Data = 0;
    es_catalog = ES_OPEN_CATALOG(tags);
}

void es_locale_close(void)
{
    if (es_locale_base == NULL) {
        return;
    }
    if (es_catalog != NULL) {
        ES_CLOSE_CATALOG(es_catalog);
        es_catalog = NULL;
    }
#if defined(__amigaos4__)
    IExec->DropInterface((struct Interface *)es_ilocale);
    es_ilocale = NULL;
    IExec->CloseLibrary(es_locale_base);
#else
    CloseLibrary((struct Library *)es_locale_base);
#endif
    es_locale_base = NULL;
}

const char *es_tr(const char *english)
{
    int lo = 0;
    int hi = ES_STRINGS_COUNT - 1;

    if (english == NULL || es_catalog == NULL) {
        return english;
    }
    /* The table is sorted by strcmp() on the English text. */
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = strcmp(english, es_strings[mid].en);

        if (c == 0) {
            return ES_GET_STR(es_catalog, es_strings[mid].id, english);
        }
        if (c < 0) {
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }
    return english;
}
