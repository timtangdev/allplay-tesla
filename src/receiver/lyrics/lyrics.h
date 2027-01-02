#pragma once

// Timed lyrics for the song the phone reports. No threads, network or X11.

#include "layout_protocol.h"
#include "now_playing.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace allplay::lyrics {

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

// For comparisons only: simplified, lower case, without spaces and punctuation.
std::string normalize(const std::string& text);
// Simplified Chinese. Japanese and Korean text stays as it is.
std::string simplify(const std::string& text);

// Without the lines that name the people who made the song. Also takes lines
// with a time for each word, "[start,length]<0,210,0>word", in milliseconds.
std::vector<Line> parseLrc(const std::string& lrc);

// The answer of lrclib.net: a list from /search or one song from /get. Only takes lyrics whose title and artist
// match and whose length differs by at most 3 s: no lyrics beat wrong ones.
std::vector<Line> choose(const std::string& json, const Song& song, int* candidates = nullptr);

std::string percentEncode(const std::string& text);
// Addresses to ask for a song, in order. The exact one answers with 2 KB, a
// search with a hundred times that, which takes the car's network many seconds.
std::vector<std::string> searches(const Song& song);

// music.163.com, which a car in China reaches within half a second. First a
// search, then the words of the best matches by their number. Nothing: the
// answer is no answer, for example a refusal.
std::vector<std::string> neteaseSearches(const Song& song);
std::optional<std::vector<std::string>> neteaseMatches(const std::string& json, const Song& song,
                                                       int* candidates = nullptr);
std::string neteaseWords(const std::string& id);
struct Words {
    std::vector<Line> lines;
    bool instrumental = false;
};
std::optional<Words> neteaseChoose(const std::string& json);

// The same for Soda Music (汽水音乐), by the addresses that Lyricify-Lyrics-Helper
// (Apache-2.0) uses. An answer with words has some 250 KB.
std::vector<std::string> sodaSearches(const Song& song);
std::optional<std::vector<std::string>> sodaMatches(const std::string& json, const Song& song,
                                                    int* candidates = nullptr);
std::string sodaWords(const std::string& id);
std::optional<Words> sodaChoose(const std::string& json);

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
    void update(const NowPlaying& now, uint64_t ms);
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

    NowPlaying now_;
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
