#pragma once

#include "lyrics_protocol.h"
#include <stdbool.h>

typedef struct {
    bool enabled;
    unsigned full, narrow; // ALLPLAY_LYRICS_LEFT etc., one for each width, set by the button
    int delay; // half seconds, positive shows the lines later
    unsigned size;  // percent
    unsigned lines; // few, some, many
    unsigned shade; // tenths of the background
    unsigned player; // ALLPLAY_LYRICS_ON_COVER etc., for both widths
} AllPlayLyricsSettings;
