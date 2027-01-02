#pragma once

// Timed lyrics for the song the phone reports. No threads, network or X11.

#include "lyrics_protocol.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace allplay::lyrics {

// What the phone plays, always complete. Players send each line as a new title:
// whoever fills this must keep the artist, the album, the length and the position
// when only the title changes. lyrics_report.h does that for NowPlaying.
struct Report {
    std::string title, artist, album, app;
    uint64_t trackId = 0;
    uint32_t durationMs = 0, elapsedMs = 0;
    uint64_t elapsedAtMs = 0; // monotonic time at which elapsedMs came
    bool hasElapsed = false, playing = false;
};

struct Line {
    uint32_t ms = 0;
    std::string text;
    bool exact = true; // false: the time is an estimate inside a longer line
};

struct Song {
    std::string title, artist;
    uint32_t durationMs = 0;
    bool operator==(const Song& o) const { return title == o.title && artist == o.artist; }
};

// What the viewer gets. The current line is in the middle.
struct Shown {
    int state = ALLPLAY_LYRICS_NONE;
    std::string song;
    std::array<std::string, ALLPLAY_LYRICS_LINES> lines;
    bool operator==(const Shown& o) const { return state == o.state && song == o.song && lines == o.lines; }
    bool operator!=(const Shown& o) const { return !(*this == o); }
};

// Some players send the line being sung as the title and "song · artist" as
// the artist. That line tells when the phone changes lines, so it corrects the
// clock, and it is shown on its own while there is nothing better.
class Engine {
public:
    void update(const Report& now, uint64_t ms);
    void clear();

    // The song to look up now, once per song.
    std::optional<Song> wanted(uint64_t ms);
    // Without lines, `why` is MISSING, OFFLINE or INSTRUMENTAL.
    void found(const Song& song, std::vector<Line> lines, uint64_t ms, int why = ALLPLAY_LYRICS_MISSING);
    void askAgain() { if (lines_.empty()) { asked_ = false; answer_ = 0; } }

    // delayMs > 0 shows every line later.
    Shown lines(uint64_t ms, int delayMs) const;

private:
    int64_t position(uint64_t ms) const;
    int indexAt(int64_t position) const;
    void follow(uint64_t ms);

    Report now_;
    Song song_;
    std::string sung_; // the phone's own line
    std::array<std::string, ALLPLAY_LYRICS_LINES - 1> before_; // and those before it, latest first
    enum class Format { Plain, Combined, Shifted, Retained };
    Format format_ = Format::Plain;
    bool asked_ = false;
    int answer_ = 0; // the state to show without lines, 0 before the question
    uint64_t answerAt_ = 0;
    uint64_t titleSince_ = 0, lastTitleMs_ = 0, askAt_ = 0, pausedAt_ = 0;
    uint32_t durationMs_ = 0, elapsedMs_ = 0, titleElapsedMs_ = 0;
    uint64_t elapsedAt_ = 0;
    bool hasElapsed_ = false, playing_ = false;
    std::vector<Line> lines_;
    std::vector<std::string> keys_; // normalized lines_
    int64_t offset_ = 0;
    int matched_ = -1;
};

} // namespace allplay::lyrics
