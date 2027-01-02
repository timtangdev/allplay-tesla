// Live vehicle speed HUD for the AllPlay viewer.
//
// The QtCar plugin publishes VAPI_vehicleSpeed (mph) converted to km/h as the
// X11 root property _ALLPLAY_SPEED_V1 (CARDINAL/32). This header samples a
// single pixel of the composed viewer frame to follow the CarPlay dark/light
// theme and renders the km/h badge into that frame: plain digits on the side
// bar, or a small card at the right edge of the map.
#ifndef ALLPLAY_DRIVE_HUD_H
#define ALLPLAY_DRIVE_HUD_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrender.h>
#include <cairo-xlib.h>
#include <cairo.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "carplay_controls.h"
#include "layout_protocol.h"

typedef struct { int x, y, w, h; } DriveBox;

static DriveBox drive_speed_box(unsigned place, int width) {
    const int x = width - 120;
    if (place == ALLPLAY_SPEED_TOP) return (DriveBox){x, 193, 100, 116}; // below the statistics panel
    if (place == ALLPLAY_SPEED_MIDDLE) return (DriveBox){x, 440, 100, 116};
    return (DriveBox){19, 193, 78, 156};
}

// Background probe: right of the side bar, clear of the badge, inside the
// composed viewer frame (not the redirected window, which QtCar keeps off
// screen and which only holds stale backing pixels).
#define DRIVE_THEME_SAMPLE_X 130
#define DRIVE_THEME_SAMPLE_Y 270

typedef struct {
    Display *d;
    Window root;
    Atom speed_atom;
    int speed, speed_shown;
    bool light_theme, theme_shown;
    unsigned place_shown;
    int64_t last_theme_us;
    Picture speed_picture;
    Picture underlay;  // clean frame below the badge, for redraws between frames
} DriveHud;

static int64_t drive_hud_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static unsigned drive_hud_mask_shift(unsigned long mask) {
    unsigned shift = 0;
    while (mask && !(mask & 1)) { mask >>= 1; ++shift; }
    return shift;
}

// Follow the CarPlay dark/light theme by sampling a pixel inside the CarPlay
// view itself (next to the badge, clear of its text). Bright backgrounds
// (299*R + 587*G + 114*B >= 129000) get dark text, dark ones get white text.
static int drive_hud_silent_error(Display *d, XErrorEvent *e) {
    (void)d;
    (void)e;
    return 0;
}

static void drive_hud_detect_theme(DriveHud *h, Drawable surface, int width, int height) {
    if (!h->d || !surface) return;
    int64_t now = drive_hud_us();
    if (now - h->last_theme_us < 500000) return;
    h->last_theme_us = now;
    if (width <= DRIVE_THEME_SAMPLE_X || height <= DRIVE_THEME_SAMPLE_Y) return;
    // Read from the composed frame pixmap that is drawn and presented, not
    // from the X window: QtCar redirects/composites the viewer off screen, so
    // window pixels stay at stale backing values and never follow the theme.
    // Ignore X errors for this probe only; a mid-resize drawable raises
    // BadMatch and would otherwise terminate the process.
    XErrorHandler prev = XSetErrorHandler(drive_hud_silent_error);
    XImage *img = XGetImage(h->d, surface, DRIVE_THEME_SAMPLE_X, DRIVE_THEME_SAMPLE_Y,
                            1, 1, AllPlanes, ZPixmap);
    XSync(h->d, False);
    if (img) {
        unsigned long pixel = XGetPixel(img, 0, 0);
        // Pixmap images can report empty masks; fall back to the default
        // visual's channel layout for the same depth.
        Visual *vis = DefaultVisual(h->d, DefaultScreen(h->d));
        unsigned long rm = img->red_mask ? img->red_mask : vis->red_mask;
        unsigned long gm = img->green_mask ? img->green_mask : vis->green_mask;
        unsigned long bm = img->blue_mask ? img->blue_mask : vis->blue_mask;
        unsigned r = (unsigned)((pixel & rm) >> drive_hud_mask_shift(rm));
        unsigned g = (unsigned)((pixel & gm) >> drive_hud_mask_shift(gm));
        unsigned b = (unsigned)((pixel & bm) >> drive_hud_mask_shift(bm));
        XDestroyImage(img);
        unsigned lum = 299 * r + 587 * g + 114 * b;
        h->light_theme = lum >= 129000;
    }
    XSetErrorHandler(prev);
}

static void drive_hud_poll(DriveHud *h, Drawable surface, int width, int height) {
    if (!h->d) return;
    Atom actual = None;
    int format = 0;
    unsigned long items = 0, leftover = 0;
    unsigned char *data = NULL;
    int speed = -1;
    int rc = XGetWindowProperty(h->d, h->root, h->speed_atom, 0, 1, False,
                                XA_CARDINAL, &actual, &format, &items, &leftover, &data);
    if (rc == Success && data && format == 32 && items == 1) {
        unsigned long v = ((unsigned long *)data)[0];
        speed = v >= 401 ? -1 : (int)v;
    }
    if (data) XFree(data);
    if (speed != h->speed) {
        h->speed = speed;
        h->last_theme_us = 0;  // force a theme sample on speed change
    }
    drive_hud_detect_theme(h, surface, width, height);
}

static Picture drive_hud_speed_picture(DriveHud *h, unsigned place) {
    if (!h->d || h->speed < 0) return None;
    if (h->speed_picture && h->speed_shown == h->speed &&
        h->theme_shown == h->light_theme && h->place_shown == place)
        return h->speed_picture;
    XRenderPictFormat *fmt = XRenderFindStandardFormat(h->d, PictStandardARGB32);
    if (!fmt) return None;
    const DriveBox box = drive_speed_box(place, 0);
    Pixmap pix = XCreatePixmap(h->d, h->root, box.w, box.h, fmt->depth);
    cairo_surface_t *surf = cairo_xlib_surface_create_with_xrender_format(
        h->d, pix, DefaultScreenOfDisplay(h->d), fmt, box.w, box.h);
    cairo_t *c = cairo_create(surf);
    cairo_set_operator(c, CAIRO_OPERATOR_CLEAR);
    cairo_paint(c);
    cairo_set_operator(c, CAIRO_OPERATOR_OVER);

    // On the map the digits need their own background.
    const bool card = place != ALLPLAY_SPEED_BAR;
    const double middle = box.w / 2., raise = card ? 26 : 0;
    if (card) {
        carplay_rounded(c, middle, box.h / 2., box.w - 1, box.h - 1, 24);
        if (h->light_theme)
            cairo_set_source_rgba(c, 1, 1, 1, .86);
        else
            cairo_set_source_rgba(c, .08, .09, .11, .78);
        cairo_fill(c);
    }

    char text[16];
    snprintf(text, sizeof text, "%d", h->speed);
    cairo_select_font_face(c, "Noto Sans CJK SC", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    double size = 62;
    cairo_set_font_size(c, size);
    cairo_text_extents_t ext;
    cairo_text_extents(c, text, &ext);
    double dy = 0;
    if (ext.width > 72.0 && ext.width > 0) {
        int shrunk = (int)(4464.0 / ext.width);
        if (shrunk < 12) shrunk = 12;
        size = (double)shrunk;
        dy = (size - 62.0) * 0.35;
        cairo_set_font_size(c, size);
        cairo_text_extents(c, text, &ext);
    }
    if (h->light_theme)
        cairo_set_source_rgba(c, .04, .05, .07, .92);
    else
        cairo_set_source_rgb(c, 1, 1, 1);
    cairo_move_to(c, middle - (card ? ext.width * .5 + ext.x_bearing : ext.x_advance * .5 + ext.x_bearing), 93.0 - raise + dy);
    cairo_show_text(c, text);

    cairo_set_font_size(c, 18);
    cairo_text_extents(c, "km/h", &ext);
    if (h->light_theme)
        cairo_set_source_rgba(c, .04, .05, .07, .62);
    else
        cairo_set_source_rgba(c, 1, 1, 1, .78);
    cairo_move_to(c, middle - (card ? ext.width * .5 + ext.x_bearing : ext.x_advance * .5 + ext.x_bearing), 123.0 - raise);
    cairo_show_text(c, "km/h");
    cairo_new_path(c);

    cairo_status_t status = cairo_status(c);
    cairo_destroy(c);
    cairo_surface_destroy(surf);
    if (h->speed_picture) XRenderFreePicture(h->d, h->speed_picture);
    h->speed_picture = None;
    if (status == CAIRO_STATUS_SUCCESS)
        h->speed_picture = XRenderCreatePicture(h->d, pix, fmt, 0, NULL);
    XFreePixmap(h->d, pix);
    h->speed_shown = h->speed;
    h->theme_shown = h->light_theme;
    h->place_shown = place;
    return h->speed_picture;
}

static void drive_hud_open(DriveHud *h, Display *d) {
    memset(h, 0, sizeof *h);
    h->d = d;
    h->root = DefaultRootWindow(d);
    h->speed_atom = XInternAtom(d, ALLPLAY_SPEED_ATOM, False);
    h->speed = h->speed_shown = -1;
}

static void drive_hud_close(DriveHud *h) {
    if (h->speed_picture && h->d) XRenderFreePicture(h->d, h->speed_picture);
    if (h->underlay && h->d) XRenderFreePicture(h->d, h->underlay);
    memset(h, 0, sizeof *h);
}

#endif
