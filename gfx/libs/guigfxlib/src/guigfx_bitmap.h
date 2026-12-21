#ifndef _GUIGFX_BITMAP_H
#define _GUIGFX_BITMAP_H	1

#include "guigfx_internal.h"

#ifdef __AROS__
#include <aros/preprocessor/variadic/cast2iptr.hpp>
#endif

int GetBitMapInfoA(struct BitMap *bm, ULONG displayID, TAGLIST tags);

#ifdef __MORPHOS__
#define GetBitMapInfo(bm, displayID, tags...) \
	({unsigned long _tags[] = { tags }; GetBitMapInfoA(bm, displayID, (TAGLIST)_tags);})
#elif defined(__AROS__)
#define GetBitMapInfo(bm, displayID, ...) \
({ \
	const IPTR __args[] = { AROS_PP_VARIADIC_CAST2IPTR(__VA_ARGS__) }; \
	GetBitMapInfoA((bm), (displayID), (TAGLIST)__args); \
})
#else
int GetBitMapInfo(struct BitMap *bm, ULONG displayID, Tag tag1, ...);
#endif

APTR ReadBitMapA(struct BitMap *bm, UWORD displayID, PALETTE palette,
	int *pixelformat, int *width, int *height, TAGLIST tags);

#ifdef __MORPHOS__
#define ReadBitMap(bm, displayID, palette, pixelformat, width, height, tags...) \
	({unsigned long _tags[] = { tags }; ReadBitMapA(bm, displayID, palette, pixelformat, width, height, (TAGLIST)_tags);})
#elif defined(__AROS__)
#define ReadBitMap(bm, displayID, palette, pixelformat, width, height, ...) \
({ \
	const IPTR __args[] = { AROS_PP_VARIADIC_CAST2IPTR(__VA_ARGS__) }; \
	ReadBitMapA((bm), (displayID), (palette), (pixelformat), (width), (height), (TAGLIST)__args); \
})
#else
APTR ReadBitMap(struct BitMap *bm, UWORD displayID, PALETTE palette, 
	int *pixelformat, int *width, int *height, Tag tag1, ...);
#endif

#endif
