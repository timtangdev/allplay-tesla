// Looks at the phone's picture now and then to tell which page it shows.
#ifndef ALLPLAY_PAGE_WATCH_H
#define ALLPLAY_PAGE_WATCH_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include "carplay_page.h"

enum { PAGE_SAMPLE_MS = 250 };

typedef struct {
    CarplayPage page, candidate;
    int64_t candidate_since, next_sample;
    bool unsampled; // a frame came too soon after the last look at the page
} PageWatch;

static int page_ignore_error(Display *d, XErrorEvent *e) {
    (void)d;
    (void)e;
    return 0;
}

// Every step-th pixel of a part of the picture, 0xRRGGBB, before anything is drawn on top.
static bool page_pixels(Display *d, Pixmap picture, int left, int top, int w, int h, int step, uint32_t *out) {
    XErrorHandler previous = XSetErrorHandler(page_ignore_error);
    XImage *image = XGetImage(d, picture, left, top, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
    XSync(d, False);
    XSetErrorHandler(previous);
    if (!image) return false;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; x += step) *out++ = (uint32_t)XGetPixel(image, x, y);
    XDestroyImage(image);
    return true;
}

// The phone's picture is w x h at x, y of the composed window with this height. Nothing
// but the picture tells the pages apart.
static void page_watch_sample(PageWatch *p, Display *d, Pixmap window, int window_h,
                              int x, int y, int w, int h, bool full, int64_t now) {
    p->unsampled = now < p->next_sample;
    if (p->unsampled) return;
    p->next_sample = now + PAGE_SAMPLE_MS;
    static uint32_t icon[PAGE_SAMPLE_W * PAGE_SAMPLE_H], strip[PAGE_BAR_MAX];
    if (!page_pixels(d, window, PAGE_X, window_h - PAGE_UP, PAGE_SAMPLE_W, PAGE_SAMPLE_H, 1, icon)) return;
    CarplayPage page = carplay_page(icon);
    // The player can also have a nine-dot shortcut. Check its bar in both cases.
    const PageBox box = full ? page_bar_full : page_bar_narrow;
    const int bar_w = (int)(w * box.w), bar_h = (int)(h * box.h);
    const int columns = (bar_w + PAGE_BAR_STEP - 1) / PAGE_BAR_STEP;
    if (columns * bar_h <= PAGE_BAR_MAX &&
        page_pixels(d, window, x + (int)(w * box.x), y + (int)(h * box.y), bar_w, bar_h, PAGE_BAR_STEP, strip) &&
        carplay_player_bar(strip, columns, bar_h)) page = PAGE_PLAYER;
    if (page != p->candidate) {
        p->candidate = page;
        p->candidate_since = now;
    }
}

// A page counts once it was there for two samples, also without a new frame.
// Whether it is another one now.
static bool page_watch_confirm(PageWatch *p, int64_t now) {
    if (p->candidate == p->page || now < p->candidate_since + PAGE_SAMPLE_MS) return false;
    p->page = p->candidate;
    return true;
}

// When to look again although the phone sends no frame, 0 for never.
static int64_t page_watch_due(const PageWatch *p) {
    return p->candidate != p->page ? p->candidate_since + PAGE_SAMPLE_MS :
           p->unsampled ? p->next_sample + PAGE_SAMPLE_MS / 2 : 0;
}

#endif
