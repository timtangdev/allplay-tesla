#pragma once

#include "layout_protocol.h"
#include "lyrics_settings.h"
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>

static inline unsigned long allplay_boot_seconds(void) {
    struct timespec ts;
    return clock_gettime(CLOCK_BOOTTIME, &ts) == 0 ? (unsigned long)ts.tv_sec : 0;
}

// Xlib returns format-32 CARDINALs as native unsigned longs.
static inline bool allplay_read_cardinals(Display *d, Atom atom, unsigned long *out,
                                          unsigned long length) {
    Atom type;
    int format;
    unsigned long count, extra;
    unsigned char *data = NULL;
    bool valid = XGetWindowProperty(d, DefaultRootWindow(d), atom, 0, length, False,
                                    XA_CARDINAL, &type, &format, &count, &extra, &data) == Success &&
                 data && type == XA_CARDINAL && format == 32 && count == length && !extra;
    if (valid) memcpy(out, data, length * sizeof(*out));
    if (data) XFree(data);
    return valid;
}

typedef struct {
    bool enabled;
    unsigned seconds;
} AllPlayRestoreSettings;

static inline AllPlayRestoreSettings allplay_read_restore(Display *d, Atom atom) {
    AllPlayRestoreSettings settings = {true, ALLPLAY_RESTORE_DEFAULT_SECONDS};
    unsigned long values[2];
    if (allplay_read_cardinals(d, atom, values, 2) && values[0] <= 1 &&
        values[1] >= ALLPLAY_RESTORE_MIN_SECONDS && values[1] <= ALLPLAY_RESTORE_MAX_SECONDS) {
        settings.enabled = values[0] != 0;
        settings.seconds = (unsigned)values[1];
    }
    return settings;
}

static inline bool allplay_read_fixed_size(Display *d, Atom atom) {
    unsigned long enabled = 0;
    return allplay_read_cardinals(d, atom, &enabled, 1) && enabled == 1;
}

static inline bool allplay_read_geofence(Display *d, Atom atom) {
    unsigned long enabled = 0;
    return allplay_read_cardinals(d, atom, &enabled, 1) && enabled == 1;
}

// One of `count` choices, or the default when unset or unknown.
static inline unsigned allplay_read_choice(Display *d, Atom atom, unsigned count, unsigned fallback) {
    unsigned long value = fallback;
    return allplay_read_cardinals(d, atom, &value, 1) && value < count ? (unsigned)value : fallback;
}

static inline AllPlayLyricsSettings allplay_read_lyrics(Display *d, Atom atom, Atom style, Atom old_style) {
    AllPlayLyricsSettings settings = {true, ALLPLAY_LYRICS_LEFT, ALLPLAY_LYRICS_LEFT, 0, 100, 1, 6, ALLPLAY_LYRICS_ON_COVER};
    unsigned long values[4];
    if (allplay_read_cardinals(d, atom, values, 4) && values[3] <= 2 * ALLPLAY_LYRICS_MAX_DELAY) {
        settings.enabled = values[0] != 0;
        if (values[1] < ALLPLAY_LYRICS_PLACES) settings.full = (unsigned)values[1];
        if (values[2] < ALLPLAY_LYRICS_PLACES) settings.narrow = (unsigned)values[2];
        settings.delay = (int)values[3] - ALLPLAY_LYRICS_MAX_DELAY;
    }
    if (!allplay_read_cardinals(d, style, values, 3)) {
        if (!allplay_read_cardinals(d, old_style, values, 3) || values[0] >= ALLPLAY_LYRICS_CHOICES) return settings;
        values[0] = 85 + 15 * values[0];
        values[2] = settings.shade;
    }
    if (values[0] >= ALLPLAY_LYRICS_MIN_SIZE && values[0] <= ALLPLAY_LYRICS_MAX_SIZE &&
        values[1] < ALLPLAY_LYRICS_CHOICES && values[2] <= ALLPLAY_LYRICS_MAX_SHADE) {
        settings.size = (unsigned)values[0];
        settings.lines = (unsigned)values[1];
        settings.shade = (unsigned)values[2];
    }
    return settings;
}

// The car's media card follows the phone unless the user turned that off.
static inline bool allplay_read_media_card(Display *d, Atom atom) {
    unsigned long enabled = 1;
    return !allplay_read_cardinals(d, atom, &enabled, 1) || enabled != 0;
}

// The status-bar settings entry defaults to on so an unset property
// keeps the original look.
static inline bool allplay_read_status_settings(Display *d, Atom atom) {
    unsigned long enabled = 1;
    return !allplay_read_cardinals(d, atom, &enabled, 1) || enabled != 0;
}

// The status-bar labels default to on so an unset property keeps the original look.
static inline bool allplay_read_status_text(Display *d, Atom atom) {
    unsigned long enabled = 1;
    return !allplay_read_cardinals(d, atom, &enabled, 1) || enabled != 0;
}
