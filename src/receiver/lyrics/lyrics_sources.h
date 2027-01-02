#pragma once

// Where the lyrics come from. Another source of the kind "search, then ask for the
// words by number" needs its four functions and a row in lookup().

#include "lyrics.h"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace allplay::lyrics {

enum class Result { Ok, Failed, Stopped };
// Fetches an address into the string. Gives up as soon as `stop` is set.
using Fetch = std::function<Result(const std::string& url, std::string& body, const std::atomic<bool>& stop)>;

struct Answer {
    std::vector<Line> lines;
    int why = ALLPLAY_LYRICS_MISSING; // without lines
    const char* source = "none";
    int candidates = 0;
};
// Asks music.163.com, Soda Music and lrclib.net, in this order, until one has lyrics.
Result lookup(const Song& song, const Fetch& fetch, const std::atomic<bool>& stop, Answer& answer);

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

} // namespace allplay::lyrics
