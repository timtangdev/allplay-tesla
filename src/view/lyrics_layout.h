// Where the lyrics go in the phone's picture. The viewer and the preview on
// the settings page share this.
#ifndef ALLPLAY_LYRICS_LAYOUT_H
#define ALLPLAY_LYRICS_LAYOUT_H

#include "carplay_page.h"
#include "lyrics_hud.h"

// On the phone's player, in shares of the picture: its cover, and the free
// space around that, below the top buttons and clear of the title and the controls.
static const PageBox page_cover_full = {.6461, .2385, .3401, .6034}, page_cover_narrow = {.3692, .1076, .3515, .4065};
static const PageBox page_spread_full = {.6417, .0962, .35, .8808}, page_spread_narrow = {.1085, .0981, .8763, .4216};
// Beside the cards of a running navigation: between the next turn and the car
// park at the left, and next to the car at the bottom.
typedef struct { double x, w, bottom, most; } PageStrip; // most: the height
static const PageStrip page_strips_full[] = {{.065, .344, .74, .43}, {.719, .221, .968, .2}},
                       page_strips_narrow[] = {{.095, .5, .73, .48}, {.52, .381, .98, .2}};

typedef struct { int x, y, w, h; } LyricsArea;

// The place is ALLPLAY_LYRICS_ON_COVER etc. on the player, ALLPLAY_LYRICS_LEFT
// etc. elsewhere. The area in a picture of w x h, of which the rows down to
// limit can be used.
static LyricsArea lyrics_layout(const AllPlayLyricsSettings *s, bool full, bool player, unsigned place,
                                int w, int h, int limit, LyricsStyle *style) {
    if (player) {
        const bool spread = place == ALLPLAY_LYRICS_SPREAD;
        const PageBox box = spread ? full ? page_spread_full : page_spread_narrow
                                   : full ? page_cover_full : page_cover_narrow;
        const LyricsArea area = {(int)(w * box.x), (int)(h * box.y), (int)(w * box.w), (int)(h * box.h)};
        *style = lyrics_style(s, full, spread ? LYRICS_SPREAD : LYRICS_COVER);
        lyrics_fill(style, area.h);
        return area;
    }
    const PageStrip strip = (full ? page_strips_full : page_strips_narrow)[place - ALLPLAY_LYRICS_LEFT];
    *style = lyrics_style(s, full, LYRICS_LOW);
    if (place == ALLPLAY_LYRICS_BOTTOM) { // narrow, and with room above it for intersection signs
        style->before = style->after = 1;
        if (full) style->size *= .84;
    }
    const int most = (int)(h * strip.most), wanted = lyrics_height(style), height = wanted > most ? most : wanted;
    const int edge = (int)(h * strip.bottom), bottom = edge > limit ? limit : edge;
    return (LyricsArea){(int)(w * strip.x), bottom - height, (int)(w * strip.w), height};
}

#endif
