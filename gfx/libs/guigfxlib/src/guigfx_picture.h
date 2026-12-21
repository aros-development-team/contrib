#ifndef _GUIGFX_PICTURE_H
#define _GUIGFX_PICTURE_H	1

#include "guigfx_internal.h"

#ifdef __AROS__
#include <aros/preprocessor/variadic/cast2iptr.hpp>
#endif

ULONG Lock_DrawHandle(PIC *pic, ULONG mode, DRAWHANDLE *dh, TAGLIST tags);

#ifdef __MORPHOS__
#define MakePicture(array, width, height, tags...) \
	({unsigned long _tags[] = { tags }; MakePictureA(array, width, height, (TAGLIST)_tags);})
#elif defined(__AROS__)
#define MakePicture(array, width, height, ...) \
({ \
	const IPTR __args[] = { AROS_PP_VARIADIC_CAST2IPTR(__VA_ARGS__) }; \
	MakePictureA((array), (width), (height), (TAGLIST)__args); \
})
#else
PIC *MakePicture(APTR array, UWORD width, UWORD height, Tag tag1, ...);
#endif

#endif
