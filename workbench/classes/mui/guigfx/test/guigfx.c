/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
/* Adapted from the MIT Guigfx.mcc tests (see ../LICENSE).
 * Run on a truecolour screen, with guigfx.library and render.library
 * installed. The program makes all pictures in memory and checks
 * - the pixels of a two-plane bitmap with two palettes, before and after a
 *   resize, and of an Intuition Image;
 * - MUIA_Guigfx_Picture: the pixels of a guigfx.library picture that is set,
 *   and size, alpha and pixels of the one that is got from a masked bitmap;
 * - MUIA_Guigfx_ShowRect given at creation before and after the bitmap;
 * - the palette of a screen with fewer colours than the bitmap has pens. */
#include <dos/dos.h>
#include <exec/memory.h>
#include <libraries/mui.h>
#include <graphics/gfx.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <guigfx/guigfx.h>
#include <render/render.h>
#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/muimaster.h>
#define __NOLIBBASE__
#include <proto/guigfx.h>
#undef __NOLIBBASE__
#include <mui/Guigfx_mcc.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static struct Library *GuiGFXBase;
static struct Screen *screen;       /* of the window, NULL for the default */
static Object *app, *win, *pic;
static int failures;

static void check(int ok, const char *what)
{
    printf("  %s: %s\n", ok ? "ok" : "WRONG", what);
    if (!ok) failures++;
}

static void pump(int ticks)
{
    while (ticks-- > 0) {
        ULONG sigs = 0;
        while (DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs) != 0)
            ;
        Delay(1);
    }
}

static int open_window(Object *image)
{
    pic = image;
    if (!image) { check(0, "Guigfx object created"); return 0; }
    check(1, "Guigfx object created");
    app = ApplicationObject,
        MUIA_Application_Title, (IPTR)"guigfxtest",
        MUIA_Application_Base, (IPTR)"GUIGFXTEST",
        SubWindow, (IPTR)(win = WindowObject,
            MUIA_Window_Title, (IPTR)"guigfxtest",
            MUIA_Window_LeftEdge, 40, MUIA_Window_TopEdge, 60,
            MUIA_Window_Width, 260, MUIA_Window_Height, 220,
            screen ? MUIA_Window_Screen : TAG_IGNORE, (IPTR)screen,
            WindowContents, (IPTR)(VGroup, Child, (IPTR)image, End),
        End),
    End;
    if (!app) { check(0, "application created"); return 0; }
    set(win, MUIA_Window_Open, TRUE);
    IPTR isopen = 0;
    get(win, MUIA_Window_Open, &isopen);
    check(isopen != 0, "window opened");
    pump(25);
    return isopen != 0;
}

static void close_window(void)
{
    if (app) { set(win, MUIA_Window_Open, FALSE); MUI_DisposeObject(app); }
    app = NULL;
}

static int near_colour(ULONG c, ULONG want)
{
    int i;
    for (i = 0; i < 24; i += 8)
        if (labs((long)((c >> i) & 255) - (long)((want >> i) & 255)) > 40) return 0;
    return 1;
}

static ULONG pixel_of(Object *o, LONG x, LONG y)
{
    return ReadRGBPixel(_rp(o), _mleft(o) + x, _mtop(o) + y) & 0xffffff;
}

/* Where a w:h picture lies in object o when fitted with its proportions. */
static void fitted(Object *o, int w, int h, int *px, int *py, int *pw, int *ph)
{
    int mw = _mwidth(o), mh = _mheight(o);
    *pw = mw; *ph = mw * h / w;
    if (*ph > mh) { *ph = mh; *pw = mh * w / h; }
    *px = (mw - *pw) / 2; *py = (mh - *ph) / 2;
}

static void check_quarters(const char *when, int w, int h, const ULONG *want)
{
    Object *o = pic;
    int px, py, pw, ph, i;
    char text[200];
    fitted(o, w, h, &px, &py, &pw, &ph);
    printf("  %s: object %dx%d, picture expected %dx%d at %d,%d\n", when, (int)_mwidth(o), (int)_mheight(o), pw, ph, px, py);
    for (i = 0; i < 4; i++) {
        int x = px + pw * ((i & 1) ? 3 : 1) / 4, y = py + ph * ((i & 2) ? 3 : 1) / 4;
        ULONG c = pixel_of(o, x, y);
        snprintf(text, sizeof text, "%s quarter %d at %d,%d is %06lx (expected %06lx)", when, i, x, y,
                 (unsigned long)c, (unsigned long)want[i]);
        check(near_colour(c, want[i]), text);
    }
    if (py > 8) {
        ULONG c = pixel_of(o, pw / 4 + px, py / 2);
        snprintf(text, sizeof text, "%s: no picture above it (%06lx)", when, (unsigned long)c);
        check(!near_colour(c, want[0]), text);
    }
}

static const ULONG quad[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
static void resize(int w, int h)
{
    IPTR v = 0;
    struct Window *iw;
    get(win, MUIA_Window_Window, &v);
    iw = (struct Window *)v;
    if (iw) ChangeWindowBox(iw, iw->LeftEdge, iw->TopEdge, w, h);
    pump(40);
}

static void t_bitmap(int grey)
{
    static ULONG palette[12] = { 0xffffffff, 0, 0,  0, 0xffffffff, 0,  0, 0, 0xffffffff,
                                 0xffffffff, 0xffffffff, 0xffffffff };
    static const ULONG greys[4] = { 0x000000, 0x3f3f3f, 0x7f7f7f, 0xbfbfbf };
    struct MUIP_Guigfx_BitMapInfo info;
    struct BitMap *bm = AllocBitMap(96, 48, 2, BMF_CLEAR, NULL);
    struct RastPort rp;
    int i;
    if (!bm) { check(0, "bitmap allocated"); return; }
    InitRastPort(&rp);
    rp.BitMap = bm;
    for (i = 0; i < 4; i++) {
        SetAPen(&rp, i);
        RectFill(&rp, (i & 1) * 48, (i >> 1) * 24, (i & 1) * 48 + 47, (i >> 1) * 24 + 23);
    }
    memset(&info, 0, sizeof info);
    info.Version = NEWIMAGE_BITMAPINFO_VERSION;
    info.Bitmap = bm;
    info.ColorTable = grey ? (ULONG *)(IPTR)MUIV_Guigfx_GreyPalette : palette;
    if (open_window(GuigfxObject,
            MUIA_Guigfx_BitmapInfo, (IPTR)&info,
            MUIA_Guigfx_Quality, MUIV_Guigfx_Quality_Best,
            MUIA_Guigfx_ScaleMode, NISMF_SCALEFREE | NISMF_KEEPASPECT_PICTURE,
        End)) {
        check_quarters(grey ? "grey bitmap" : "bitmap", 96, 48, grey ? greys : quad);
        resize(420, 320);
        check_quarters("larger", 96, 48, grey ? greys : quad);
    }
    close_window();
    FreeBitMap(bm);
}

/* 32x16, depth 2: pens 0..3 in quarters, as Intuition image data */
static UWORD image_data[2 * 16 * 2];

static void t_image(void)
{
    static ULONG palette[12] = { 0xffffffff, 0, 0,  0, 0xffffffff, 0,  0, 0, 0xffffffff,
                                 0xffffffff, 0xffffffff, 0xffffffff };
    struct Image img;
    struct MUIP_Guigfx_ImageInfo info;
    int y;
    for (y = 0; y < 16; y++) {
        /* plane 0: right half; plane 1: bottom half */
        image_data[y * 2] = 0x0000; image_data[y * 2 + 1] = 0xffff;
        image_data[32 + y * 2] = image_data[32 + y * 2 + 1] = y >= 8 ? 0xffff : 0;
    }
    memset(&img, 0, sizeof img);
    img.Width = 32; img.Height = 16; img.Depth = 2;
    img.ImageData = image_data;
    img.PlanePick = 3;
    memset(&info, 0, sizeof info);
    info.Version = NEWIMAGE_IMAGEINFO_VERSION;
    info.Image = &img;
    info.ColorTable = palette;
    if (open_window(GuigfxObject,
            MUIA_Guigfx_ImageInfo, (IPTR)&info,
            MUIA_Guigfx_ScaleMode, NISMF_SCALEFREE | NISMF_KEEPASPECT_PICTURE,
        End))
        check_quarters("image", 32, 16, quad);
    close_window();
}

/* A two-plane bitmap with the pens 0 to 3 in its quarters */
static struct BitMap *quarters(int w, int h)
{
    struct BitMap *bm = AllocBitMap(w, h, 2, BMF_CLEAR, NULL);
    struct RastPort rp;
    int i;

    if (!bm) { check(0, "bitmap allocated"); return NULL; }
    InitRastPort(&rp);
    rp.BitMap = bm;
    for (i = 0; i < 4; i++) {
        SetAPen(&rp, i);
        RectFill(&rp, (i & 1) * (w / 2), (i >> 1) * (h / 2),
                 (i & 1) * (w / 2) + w / 2 - 1, (i >> 1) * (h / 2) + h / 2 - 1);
    }
    return bm;
}

static ULONG quad_rgb32[12] = { 0xffffffff, 0, 0,  0, 0xffffffff, 0,  0, 0, 0xffffffff,
                                0xffffffff, 0xffffffff, 0xffffffff };

/* A guigfx.library picture is shown, and got back as it was set */
static void t_picture_set(void)
{
    static ULONG argb[96 * 48];
    struct TagItem tags[] = { { GGFX_PixelFormat, PIXFMT_0RGB_32 },
        { GGFX_Independent, TRUE }, { TAG_DONE, 0 } };
    APTR picture;
    IPTR got = 0;
    int x, y;

    for (y = 0; y < 48; y++)
        for (x = 0; x < 96; x++)
            argb[y * 96 + x] = quad[(y / 24) * 2 + x / 48];
    picture = MakePictureA(argb, 96, 48, tags);
    check(picture != NULL, "guigfx.library picture made");
    if (!picture) return;
    if (open_window(GuigfxObject,
            MUIA_Guigfx_Picture, (IPTR)picture,
            MUIA_Guigfx_ScaleMode, NISMF_SCALEFREE | NISMF_KEEPASPECT_PICTURE,
        End)) {
        check_quarters("picture", 96, 48, quad);
        get(pic, MUIA_Guigfx_Picture, &got);
        check((APTR)got == picture, "get returns the picture that was set");
    }
    close_window();
    DeletePicture(picture);
}

/* The picture got from a bitmap with a mask has that mask as its alpha. The
   mask leaves out the left half. */
static void t_picture_get(void)
{
    static UBYTE mask[2 * 16] __attribute__((aligned(4)));
    struct MUIP_Guigfx_BitMapInfo info;
    struct BitMap *bm = quarters(16, 16);
    IPTR picture = 0, w = 0, h = 0, alpha = 0, format = 0, raw = 0;
    struct TagItem tags[] = { { PICATTR_Width, (IPTR)&w }, { PICATTR_Height, (IPTR)&h },
        { PICATTR_AlphaPresent, (IPTR)&alpha }, { PICATTR_PixelFormat, (IPTR)&format },
        { PICATTR_RawData, (IPTR)&raw }, { TAG_DONE, 0 } };
    Object *o, *again;
    int y;

    if (!bm) return;
    for (y = 0; y < 16; y++) mask[2 * y + 1] = 0xff;
    memset(&info, 0, sizeof info);
    info.Version = NEWIMAGE_BITMAPINFO_VERSION;
    info.Bitmap = bm;
    info.ColorTable = quad_rgb32;
    info.Mask = mask;
    o = GuigfxObject, MUIA_Guigfx_BitmapInfo, (IPTR)&info, End;
    check(o != NULL, "object with a masked bitmap");
    if (o) get(o, MUIA_Guigfx_Picture, &picture);
    check(picture != 0, "get makes a guigfx.library picture");
    if (picture) {
        GetPictureAttrsA((APTR)picture, tags);
        check(w == 16 && h == 16, "it has the size of the bitmap");
        check(alpha != 0, "it has alpha");
        check(format == PIXFMT_0RGB_32 && raw, "it has 32 bit pixels");
        if (format == PIXFMT_0RGB_32 && raw) {
            const ULONG *px = (const ULONG *)raw;
            check(px[0] >> 24 == 0, "a masked pixel is transparent");
            check(px[15] == 0xff00ff00, "another one is opaque green");
        }
        again = GuigfxObject,
            MUIA_Guigfx_Picture, picture,
            MUIA_Guigfx_Transparency, NITRF_MASK,
        End;
        check(again != NULL, "a second object with this picture");
        if (open_window(again)) {
            ULONG c = pixel_of(again, 3, 3);
            printf("  left %06lx, right %06lx\n", (unsigned long)c,
                   (unsigned long)pixel_of(again, 12, 3));
            check(!near_colour(c, quad[0]), "the background shows through the mask");
            check(near_colour(pixel_of(again, 12, 3), quad[1]), "the other half is drawn");
        }
        close_window();
    }
    if (o) MUI_DisposeObject(o);
    FreeBitMap(bm);
}

/* The rectangle given at creation is used wherever its tag stands */
static void t_showrect(void)
{
    static const struct Rect32 want = { 48, 0, 96, 24 };
    struct MUIP_Guigfx_BitMapInfo info;
    struct BitMap *bm = quarters(96, 48);
    int first;

    if (!bm) return;
    memset(&info, 0, sizeof info);
    info.Version = NEWIMAGE_BITMAPINFO_VERSION;
    info.Bitmap = bm;
    info.ColorTable = quad_rgb32;
    for (first = 0; first < 2; first++) {
        const char *when = first ? "ShowRect before the bitmap" : "ShowRect after the bitmap";
        Object *o = GuigfxObject,
            first ? MUIA_Guigfx_ShowRect : TAG_IGNORE, (IPTR)&want,
            MUIA_Guigfx_BitmapInfo, (IPTR)&info,
            first ? TAG_IGNORE : MUIA_Guigfx_ShowRect, (IPTR)&want,
        End;
        struct Rect32 *got = NULL;

        if (open_window(o)) {
            get(o, MUIA_Guigfx_ShowRect, &got);
            check(got && !memcmp(got, &want, sizeof want), when);
            check(near_colour(pixel_of(o, 4, 4), quad[1]), "that part is drawn");
        }
        close_window();
    }
    FreeBitMap(bm);
}

/* Pens the screen has no colour for are black */
static void t_palette(void)
{
    struct MUIP_Guigfx_BitMapInfo info;
    struct BitMap *bm = AllocBitMap(32, 32, 8, BMF_CLEAR, NULL);
    struct RastPort rp;

    screen = OpenScreenTags(NULL, SA_LikeWorkbench, TRUE,
        SA_ColorMapEntries, 64, SA_Title, (IPTR)"guigfx palette", TAG_DONE);
    if (!bm || !screen) {
        check(0, "bitmap and screen for the palette");
    } else {
        InitRastPort(&rp);
        rp.BitMap = bm;
        SetAPen(&rp, 200);
        RectFill(&rp, 0, 0, 31, 31);
        memset(&info, 0, sizeof info);
        info.Version = NEWIMAGE_BITMAPINFO_VERSION;
        info.Bitmap = bm;
        info.ColorTable = quad_rgb32;
        if (open_window(GuigfxObject, MUIA_Guigfx_BitmapInfo, (IPTR)&info, End)) {
            printf("  the screen has %u colours\n", (unsigned)screen->ViewPort.ColorMap->Count);
            check(screen->ViewPort.ColorMap->Count <= 200, "the screen has no pen 200");
            info.ColorTable = (ULONG *)(IPTR)MUIV_Guigfx_CurrentPalette;
            set(pic, MUIA_Guigfx_BitmapInfo, &info);
            pump(10);
            check(pixel_of(pic, 4, 4) == 0, "a pen beyond the ColorMap is black");
        }
        close_window();
    }
    if (screen) CloseScreen(screen);
    screen = NULL;
    if (bm) FreeBitMap(bm);
}

int main(void)
{
    t_bitmap(0);
    t_bitmap(1);
    t_image();
    t_showrect();
    t_palette();
    GuiGFXBase = OpenLibrary((CONST_STRPTR)"guigfx.library", 15);
    check(GuiGFXBase != NULL, "guigfx.library opened");
    if (GuiGFXBase) {
        t_picture_set();
        t_picture_get();
        CloseLibrary(GuiGFXBase);
    }
    puts(failures ? "FAIL Guigfx" : "PASS Guigfx");
    return failures ? RETURN_ERROR : RETURN_OK;
}
