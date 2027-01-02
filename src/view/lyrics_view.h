// Puts the lyrics into the composed window and moves them from line to line. Knows
// neither the phone's pages nor the rest of the viewer: LyricsFrame says all it needs.
#ifndef ALLPLAY_LYRICS_VIEW_H
#define ALLPLAY_LYRICS_VIEW_H

#include <X11/Xlib.h>
#include <X11/extensions/Xrender.h>
#include <cairo-xlib.h>
#include <cairo-xlib-xrender.h>
#include "lyrics_layout.h"
#include "view_stats.h"

enum { LYRICS_FADE_MS = 220, LYRICS_SLIDE_MS = 500 };

typedef struct {
    Display *d;
    Window win;
    Picture back, target; // the composed window, and the real one that gets it when it is complete
    LyricsArea video;     // the phone's picture in it
    int limit;            // rows below cannot be used
    bool full;            // the wide layout
    bool player;          // the phone's player, where the lyrics have places of their own
    bool covered;         // this page has no room for them
    const AllPlayLyricsSettings *settings;
} LyricsFrame;

typedef struct { Picture panel, words; } LyricsPicture;

typedef struct {
    Atom atom;
    LyricsText text, shown; // from the receiver, in the picture
    LyricsPicture picture, old;
    Picture underlay;
    LyricsArea area;
    LyricsStyle style;
    int64_t fade_from, drawn;
    bool sliding; // from `from` to `shown`, one line further
    LyricsText from;
    bool fading;
} LyricsView;

// Where the lyrics go: on the phone's player and on other pages in the place the
// user chose there with the button.
static bool lyrics_area(const LyricsFrame *f, LyricsArea *area, LyricsStyle *style) {
    const AllPlayLyricsSettings *s = f->settings;
    const unsigned place = f->player ? s->player : f->full ? s->full : s->narrow;
    if (place == (f->player ? ALLPLAY_LYRICS_NOT_PLAYER : ALLPLAY_LYRICS_HIDDEN)) return false;
    const LyricsArea r = f->video;
    const LyricsArea a = lyrics_layout(s, f->full, f->player, place, r.w, r.h, f->limit - r.y, style);
    *area = (LyricsArea){r.x + a.x, r.y + a.y, a.w, a.h};
    return f->player || (area->y >= 0 && area->y + area->h <= f->limit);
}

// A part of the lyrics, or a moment of the way to the next line.
static Picture lyrics_part(const LyricsView *l, const LyricsFrame *f, LyricsArea r, int part, double slide) {
    const LyricsText *t = &l->shown;
    XRenderPictFormat *fmt = XRenderFindStandardFormat(f->d, PictStandardARGB32);
    if (lyrics_empty(t) || !fmt) return None;
    Pixmap pix = XCreatePixmap(f->d, f->win, r.w, r.h, fmt->depth);
    cairo_surface_t *surface = cairo_xlib_surface_create_with_xrender_format(
        f->d, pix, DefaultScreenOfDisplay(f->d), fmt, r.w, r.h);
    cairo_t *c = cairo_create(surface);
    cairo_set_operator(c, CAIRO_OPERATOR_CLEAR);
    cairo_paint(c);
    cairo_set_operator(c, CAIRO_OPERATOR_OVER);
    if (slide < 1) lyrics_slide(c, &l->from, t, r.w, r.h, &l->style, slide);
    else lyrics_draw(c, t, r.w, r.h, &l->style, part);
    const cairo_status_t status = cairo_status(c);
    cairo_destroy(c);
    cairo_surface_destroy(surface);
    const Picture picture = status == CAIRO_STATUS_SUCCESS ? XRenderCreatePicture(f->d, pix, fmt, 0, NULL) : None;
    XFreePixmap(f->d, pix);
    return picture;
}

static Picture lyrics_underlay(const LyricsFrame *f, int w, int h) {
    XRenderPictFormat *fmt = XRenderFindVisualFormat(f->d, DefaultVisual(f->d, DefaultScreen(f->d)));
    Pixmap pix = XCreatePixmap(f->d, f->win, w, h, fmt->depth);
    Picture picture = XRenderCreatePicture(f->d, pix, fmt, 0, NULL);
    XFreePixmap(f->d, pix);
    return picture;
}

static void lyrics_free(Display *d, Picture *picture) {
    if (*picture) XRenderFreePicture(d, *picture);
    *picture = None;
}

static void lyrics_free_both(Display *d, LyricsPicture *picture) {
    lyrics_free(d, &picture->panel);
    lyrics_free(d, &picture->words);
}

static void lyrics_close(LyricsView *l, Display *d) {
    lyrics_free_both(d, &l->picture);
    lyrics_free_both(d, &l->old);
    lyrics_free(d, &l->underlay);
}

static void lyrics_faded(const LyricsFrame *f, Picture picture, LyricsArea r, double level) {
    if (!picture || level <= 0) return;
    const XRenderColor color = {0, 0, 0, (unsigned short)(level * 0xffff)};
    const Picture mask = level < 1 ? XRenderCreateSolidFill(f->d, &color) : None;
    XRenderComposite(f->d, PictOpOver, picture, mask, f->back, 0, 0, 0, 0, r.x, r.y, r.w, r.h);
    if (mask) XRenderFreePicture(f->d, mask);
}

// With each video frame (full) the lyrics go on top of the composed window. A new line
// between two frames only repaints its own area from a saved crop.
static void lyrics_present(LyricsView *l, const LyricsFrame *f, bool full) {
    LyricsArea r;
    LyricsStyle style;
    if (!lyrics_area(f, &r, &style)) return;
    Display *d = f->d;
    const int64_t now = view_time_us() / 1000;
    if (memcmp(&r, &l->area, sizeof r) || style.size != l->style.size ||
        style.after != l->style.after || style.shade != l->style.shade || style.fit != l->style.fit) {
        lyrics_close(l, d);
        memset(&l->shown, 0, sizeof l->shown);
        l->sliding = false;
        l->area = r;
        l->style = style;
    }
    if (full) {
        if (!l->underlay) l->underlay = lyrics_underlay(f, r.w, r.h);
        XRenderComposite(d, PictOpSrc, f->back, None, l->underlay, r.x, r.y, 0, 0, 0, 0, r.w, r.h);
    } else if (!l->underlay) return;
    static const LyricsText nothing;
    const LyricsText *text = f->covered ? &nothing : &l->text;
    // A line that comes while the last one still moves waits for it, at most this long.
    const bool wait = l->sliding && now - l->fade_from < LYRICS_SLIDE_MS && lyrics_next(&l->shown, text);
    if (!wait && memcmp(text, &l->shown, sizeof *text)) {
        lyrics_free_both(d, &l->old);
        l->old = l->picture;
        l->sliding = l->old.words && lyrics_next(&l->shown, text);
        if (l->sliding) l->from = l->shown;
        l->shown = *text;
        l->picture = (LyricsPicture){lyrics_part(l, f, r, LYRICS_PANEL, 1), lyrics_part(l, f, r, LYRICS_WORDS, 1)};
        l->fade_from = now;
    }
    const double level = (double)(now - l->fade_from) / (l->sliding ? LYRICS_SLIDE_MS : LYRICS_FADE_MS);
    l->drawn = now;
    if (!full) XRenderComposite(d, PictOpSrc, l->underlay, None, f->back, 0, 0, 0, 0, r.x, r.y, r.w, r.h);
    if (level >= 1) lyrics_free_both(d, &l->old);
    if (l->sliding && level < 1) {
        Picture moment = lyrics_part(l, f, r, 0, level);
        lyrics_faded(f, moment, r, 1);
        lyrics_free(d, &moment);
    } else {
        l->sliding = false;
        // The panel stays. The old words go before the new ones come, two lines on
        // top of each other cannot be read.
        if (l->picture.panel) lyrics_faded(f, l->picture.panel, r, l->old.panel || level > 1 ? 1 : level);
        else lyrics_faded(f, l->old.panel, r, 1 - level);
        lyrics_faded(f, l->old.words, r, 1 - 2 * level);
        const double words = l->old.words ? 2 * level - 1 : level;
        lyrics_faded(f, l->picture.words, r, words < 1 ? words : 1);
    }
    l->fading = level < 1;
    if (!full) XRenderComposite(d, PictOpSrc, f->back, None, f->target, r.x, r.y, 0, 0, r.x, r.y, r.w, r.h);
}

// When the next step of a fade is due, 0 without one.
static int64_t lyrics_due(const LyricsView *l, const LyricsFrame *f) {
    LyricsArea r;
    LyricsStyle style;
    return l->fading && lyrics_area(f, &r, &style) ? l->drawn + 16 : 0;
}

// Takes the lines from the receiver. Whether they are others now.
static bool lyrics_receive(LyricsView *l, Display *d) {
    Atom type = None;
    int format = 0;
    unsigned long count = 0, extra = 0;
    unsigned char *data = NULL;
    static LyricsText text;
    memset(&text, 0, sizeof text);
    if (XGetWindowProperty(d, DefaultRootWindow(d), l->atom, 0, sizeof text / 4 + 4, False, AnyPropertyType,
                           &type, &format, &count, &extra, &data) == Success && data && format == 8)
        lyrics_parse(&text, (const char *)data, count);
    if (data) XFree(data);
    if (!memcmp(&text, &l->text, sizeof text)) return false;
    l->text = text;
    return true;
}

#endif
