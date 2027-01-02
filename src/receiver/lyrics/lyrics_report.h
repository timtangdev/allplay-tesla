#pragma once

// The only place where the lyrics meet the iAP2 types. Another source of the
// phone's state needs another function like this one, nothing else.

#include "lyrics.h"
#include "now_playing.h"

namespace allplay::lyrics {

inline Report report(const NowPlaying& now) {
    Report out;
    out.title = now.title;
    out.artist = now.artist;
    out.album = now.album;
    out.app = now.app;
    out.trackId = now.trackId;
    out.durationMs = now.durationMs;
    out.elapsedMs = now.elapsedMs;
    out.elapsedAtMs = now.elapsedAtMs;
    out.hasElapsed = now.hasElapsed;
    out.playing = now.playback == NowPlaying::Playback::Playing;
    return out;
}

} // namespace allplay::lyrics
