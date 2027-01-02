#pragma once

// X11 root properties for the lyrics, next to those in layout_protocol.h.

// Receiver -> viewer: UTF8_STRING of "state", "song · artist" and eleven lines,
// separated by \n. The current one is in the middle, or the last one without
// lyrics, below what the phone sent before. Deleted without a song.
#define ALLPLAY_LYRICS_ATOM "_ALLPLAY_LYRICS_V4"
enum {
    ALLPLAY_LYRICS_NONE, ALLPLAY_LYRICS_TIMED,
    ALLPLAY_LYRICS_PHONE,     // only the lines the phone sent so far
    ALLPLAY_LYRICS_SEARCHING, // from here on with the phone's lines, if it sends any
    ALLPLAY_LYRICS_MISSING, ALLPLAY_LYRICS_OFFLINE, ALLPLAY_LYRICS_INSTRUMENTAL,
    ALLPLAY_LYRICS_QUIET,     // nothing found, and that was shown long enough
    ALLPLAY_LYRICS_STATES
};
enum { ALLPLAY_LYRICS_AROUND = 5, ALLPLAY_LYRICS_LINES = 2 * ALLPLAY_LYRICS_AROUND + 1 };
// Viewer-owned preference: CARDINAL/32 [on, place in full screen, place in the
// narrow view, delay in half seconds + ALLPLAY_LYRICS_MAX_DELAY]. Older versions
// wrote 0 and 1 for the places. Missing means on, at the left, without a delay.
// The receiver gets "lyrics on delay".
#define ALLPLAY_LYRICS_SETTINGS_ATOM "_ALLPLAY_LYRICS_SETTINGS_V1"
enum { ALLPLAY_LYRICS_LINE = 600, ALLPLAY_LYRICS_MAX_DELAY = 10 };
// Viewer-owned preference: CARDINAL/32 [size in percent, lines as a choice from
// 0 to 2, background in tenths]. Missing means V1, which had [size, lines in
// full screen, lines in the narrow view] as choices, or else 100 %, the middle
// choice and 6.
#define ALLPLAY_LYRICS_STYLE_ATOM "_ALLPLAY_LYRICS_STYLE_V3"
#define ALLPLAY_LYRICS_STYLE_V1_ATOM "_ALLPLAY_LYRICS_STYLE_V1"
// Viewer-owned preference: CARDINAL/32, where the lyrics go on the phone's player:
// 0 on the cover, 1 on the cover and the free space around it, 3 nowhere.
// Missing and the former 2 mean 0. Set by the same button.
#define ALLPLAY_LYRICS_PLAYER_ATOM "_ALLPLAY_LYRICS_PLAYER_V1"
enum { ALLPLAY_LYRICS_ON_COVER, ALLPLAY_LYRICS_SPREAD, ALLPLAY_LYRICS_NOT_PLAYER = 3, ALLPLAY_LYRICS_PLAYERS };
enum { ALLPLAY_LYRICS_HIDDEN, ALLPLAY_LYRICS_LEFT, ALLPLAY_LYRICS_BOTTOM, ALLPLAY_LYRICS_PLACES };
enum { ALLPLAY_LYRICS_CHOICES = 3, ALLPLAY_LYRICS_MIN_SIZE = 70, ALLPLAY_LYRICS_MAX_SIZE = 140,
       ALLPLAY_LYRICS_SIZE_STEP = 5, ALLPLAY_LYRICS_MAX_SHADE = 10 };
