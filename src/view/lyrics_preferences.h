// The lyrics settings as root properties, so that they survive a restart of the viewer.
#ifndef ALLPLAY_LYRICS_PREFERENCES_H
#define ALLPLAY_LYRICS_PREFERENCES_H

#include "layout_preferences.h"
#include "lyrics_settings.h"

typedef struct { Atom settings, style, player; } LyricsAtoms; // 0 before lyrics_load

static AllPlayLyricsSettings lyrics_read_settings(Display *d, Atom atom, Atom style, Atom old_style) {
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

static AllPlayLyricsSettings lyrics_load(Display *d, LyricsAtoms *atoms) {
    *atoms = (LyricsAtoms){XInternAtom(d, ALLPLAY_LYRICS_SETTINGS_ATOM, False),
                           XInternAtom(d, ALLPLAY_LYRICS_STYLE_ATOM, False),
                           XInternAtom(d, ALLPLAY_LYRICS_PLAYER_ATOM, False)};
    AllPlayLyricsSettings settings = lyrics_read_settings(d, atoms->settings, atoms->style,
                                                          XInternAtom(d, ALLPLAY_LYRICS_STYLE_V1_ATOM, False));
    settings.player = allplay_read_choice(d, atoms->player, ALLPLAY_LYRICS_PLAYERS, ALLPLAY_LYRICS_ON_COVER);
    if (settings.player == 2) settings.player = ALLPLAY_LYRICS_ON_COVER;
    return settings;
}

static void lyrics_write(Display *d, Atom atom, const unsigned long *values, int count) {
    XChangeProperty(d, DefaultRootWindow(d), atom, XA_CARDINAL, 32, PropModeReplace,
                    (const unsigned char *)values, count);
    XFlush(d);
}

// Writes what changed from a to b.
static void lyrics_save(Display *d, const LyricsAtoms *atoms, const AllPlayLyricsSettings *a,
                        const AllPlayLyricsSettings *b) {
    if (!atoms->settings) return;
    if (a->enabled != b->enabled || a->full != b->full || a->narrow != b->narrow || a->delay != b->delay)
        lyrics_write(d, atoms->settings, (const unsigned long[]){b->enabled, b->full, b->narrow,
                     (unsigned long)(b->delay + ALLPLAY_LYRICS_MAX_DELAY)}, 4);
    if (a->size != b->size || a->lines != b->lines || a->shade != b->shade)
        lyrics_write(d, atoms->style, (const unsigned long[]){b->size, b->lines, b->shade}, 3);
    if (a->player != b->player)
        lyrics_write(d, atoms->player, (const unsigned long[]){b->player}, 1);
}

#endif
