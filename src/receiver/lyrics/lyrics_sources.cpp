#include "lyrics_sources.h"

#include "lyrics_text.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <utility>

namespace allplay::lyrics {
namespace {

constexpr double kMaxLengthDifference = 3.0;

// Just enough JSON for an array of flat objects.
struct Json {
    const std::string& s;
    size_t i = 0;

    void blank() { while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) ++i; }
    bool take(char c) { blank(); if (i >= s.size() || s[i] != c) return false; ++i; return true; }
    bool hex(char32_t& out) {
        if (i + 4 > s.size()) return false;
        out = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i++];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                          c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            out = out << 4 | char32_t(d);
        }
        return true;
    }
    bool string(std::string& out) {
        out.clear();
        if (!take('"')) return false;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i >= s.size()) return false;
            c = s[i++];
            if (c == 'n') out += '\n';
            else if (c == 't') out += '\t';
            else if (c == 'r' || c == 'b' || c == 'f') continue;
            else if (c == 'u') {
                char32_t v, low;
                if (!hex(v)) return false;
                if (v >= 0xd800 && v < 0xdc00 && s.compare(i, 2, "\\u") == 0) {
                    i += 2;
                    if (!hex(low)) return false;
                    v = 0x10000 + ((v - 0xd800) << 10) + (low - 0xdc00);
                }
                append(out, v);
            } else out += c;
        }
        return false;
    }
    // A string, or the text of a number, true, false or null.
    bool value(std::string& out) {
        blank();
        if (i < s.size() && s[i] == '"') return string(out);
        const size_t start = i;
        while (i < s.size() && (std::isalnum(uint8_t(s[i])) || s[i] == '-' || s[i] == '+' || s[i] == '.')) ++i;
        out = s.substr(start, i - start);
        return i > start;
    }
    bool object(std::map<std::string, std::string>& out) {
        out.clear();
        if (!take('{')) return false;
        if (take('}')) return true;
        do {
            std::string key, text;
            if (!string(key) || !take(':') || !value(text)) return false;
            out[key] = text;
        } while (take(','));
        return take('}');
    }
    // Nested values: the callback consumes the value of each member or item.
    template<class F> bool members(F member) {
        if (++depth > 32 || !take('{')) return false;
        if (!take('}')) {
            do {
                std::string key;
                if (!string(key) || !take(':') || !member(key)) return false;
            } while (take(','));
            if (!take('}')) return false;
        }
        --depth;
        return true;
    }
    template<class F> bool items(F item) {
        if (++depth > 32 || !take('[')) return false;
        if (!take(']')) {
            do {
                if (!item()) return false;
            } while (take(','));
            if (!take(']')) return false;
        }
        --depth;
        return true;
    }
    bool skip() {
        std::string ignored;
        blank();
        if (i < s.size() && s[i] == '{') return members([&](const std::string&) { return skip(); });
        if (i < s.size() && s[i] == '[') return items([&] { return skip(); });
        return value(ignored);
    }
    bool isObject() { blank(); return i < s.size() && s[i] == '{'; }
    bool isArray() { blank(); return i < s.size() && s[i] == '['; }
    int depth = 0;
};

// Is that the song? Negative: no. Otherwise the smaller the better.
class Matcher {
public:
    explicit Matcher(const Song& song)
        : title_(normalize(song.title)), plain_(normalize(bare(song.title))), seconds_(song.durationMs / 1000.) {
        for (const auto& a : artists(song.artist)) names_.push_back(normalize(a));
    }
    double score(const std::string& title, const std::string& artist, double seconds) const {
        const bool same = normalize(title) == title_;
        if (!same && (plain_.empty() || normalize(bare(title)) != plain_)) return -1;
        const auto theirs = normalize(artist);
        if (!std::any_of(names_.begin(), names_.end(), [&](const std::string& n) {
                return !n.empty() && !theirs.empty() &&
                       (theirs.find(n) != std::string::npos || n.find(theirs) != std::string::npos);
            })) return -1;
        const double off = std::fabs(seconds - seconds_);
        return seconds_ > 0 && off <= kMaxLengthDifference ? off + (same ? 0 : 5) : -1;
    }
private:
    std::string title_, plain_;
    std::vector<std::string> names_;
    double seconds_;
};

} // namespace

std::vector<Line> choose(const std::string& json, const Song& song, int* candidates) {
    const Matcher matcher(song);
    Json in{json};
    std::map<std::string, std::string> item;
    std::string best;
    double bestScore = 1e9;
    int count = 0;
    in.take('['); // or a single song
    while (in.object(item)) {
        ++count;
        const auto& text = item["syncedLyrics"];
        const double score = matcher.score(item["trackName"], item["artistName"], std::atof(item["duration"].c_str()));
        if (score >= 0 && score < bestScore && text.size() > 20) {
            bestScore = score;
            best = text;
        }
        if (!in.take(',')) break;
    }
    if (candidates) *candidates = count;
    return best.empty() ? std::vector<Line>{} : parseLrc(best);
}

std::string percentEncode(const std::string& text) {
    std::string out;
    for (const char ch : text) {
        const auto c = uint8_t(ch);
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') { out += ch; continue; }
        static const char digits[] = "0123456789ABCDEF";
        out += '%';
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::vector<std::string> searches(const Song& song) {
    const auto names = artists(song.artist);
    if (song.title.empty() || names.empty()) return {};
    const std::string base = "https://lrclib.net/api/";
    const auto exact = "track_name=" + percentEncode(song.title) + "&artist_name=" + percentEncode(names[0]);
    const auto plain = bare(song.title);
    return {base + "get?" + exact + "&duration=" + std::to_string((song.durationMs + 500) / 1000),
            base + "search?" + exact,
            base + "search?q=" + percentEncode((plain.empty() ? song.title : plain) + " " + names[0])};
}

namespace {
// The numbers of the songs that match, the best ones first.
class Numbers {
public:
    void add(double score, const std::string& id) {
        // The number goes into an address.
        if (score >= 0 && !id.empty() && id.size() < 20 && id.find_first_not_of("0123456789") == std::string::npos)
            found_.emplace_back(score, id);
    }
    std::vector<std::string> best() {
        std::stable_sort(found_.begin(), found_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<std::string> ids;
        for (const auto& f : found_) if (ids.size() < 3) ids.push_back(f.second);
        return ids;
    }
private:
    std::vector<std::pair<double, std::string>> found_;
};
} // namespace

static std::vector<std::string> byName(const std::string& base, const Song& song) {
    const auto names = artists(song.artist);
    if (song.title.empty() || names.empty()) return {};
    std::vector<std::string> out{base + percentEncode(song.title + " " + names[0])};
    const auto plain = bare(song.title);
    if (!plain.empty() && plain != song.title) out.push_back(base + percentEncode(plain + " " + names[0]));
    return out;
}

std::vector<std::string> neteaseSearches(const Song& song) {
    return byName("https://music.163.com/api/search/get?type=1&limit=10&s=", song);
}

std::optional<std::vector<std::string>> neteaseMatches(const std::string& json, const Song& song, int* candidates) {
    const Matcher matcher(song);
    Numbers matches;
    std::string code;
    int count = 0;
    Json in{json};
    const auto artist = [&](std::string& names) {
        return in.members([&](const std::string& key) {
            std::string name;
            if (key != "name") return in.skip();
            if (!in.value(name)) return false;
            names += (names.empty() ? "" : "/") + name;
            return true;
        });
    };
    const auto track = [&] {
        std::string id, name, names, duration;
        if (!in.isObject() || !in.members([&](const std::string& key) {
                if (key == "id") return in.value(id);
                if (key == "name") return in.value(name);
                if (key == "duration") return in.value(duration);
                if (key == "artists" && in.isArray()) return in.items([&] { return artist(names); });
                return in.skip();
            })) return false;
        ++count;
        const double score = matcher.score(name, names, std::atof(duration.c_str()) / 1000);
        matches.add(score, id);
        return true;
    };
    const bool valid = in.members([&](const std::string& key) {
        if (key == "code") return in.value(code);
        if (key != "result" || !in.isObject()) return in.skip();
        return in.members([&](const std::string& inner) {
            return inner == "songs" && in.isArray() ? in.items(track) : in.skip();
        });
    });
    if (!valid || code != "200") return std::nullopt;
    if (candidates) *candidates = count;
    return matches.best();
}

std::vector<std::string> sodaSearches(const Song& song) {
    return byName("https://api-vehicle.volcengine.com/v2/search/type?search_source=qishui&search_type=music&limit=10&keyword=", song);
}

std::optional<std::vector<std::string>> sodaMatches(const std::string& json, const Song& song, int* candidates) {
    const Matcher matcher(song);
    Numbers matches;
    std::string code;
    int count = 0;
    Json in{json};
    const auto track = [&] {
        std::string id, name, artist, seconds;
        if (!in.isObject() || !in.members([&](const std::string& key) {
                if (key == "item_id") return in.value(id);
                if (key == "title") return in.value(name);
                if (key == "duration") return in.value(seconds);
                if (key != "author_info" || !in.isObject()) return in.skip();
                return in.members([&](const std::string& inner) { return inner == "name" ? in.value(artist) : in.skip(); });
            })) return false;
        ++count;
        matches.add(matcher.score(name, artist, std::atof(seconds.c_str())), id);
        return true;
    };
    const bool valid = in.members([&](const std::string& key) {
        if (key == "errno") return in.value(code);
        if (key != "data" || !in.isObject()) return in.skip();
        return in.members([&](const std::string& inner) {
            return inner == "list" && in.isArray() ? in.items(track) : in.skip();
        });
    });
    if (!valid || code != "0") return std::nullopt;
    if (candidates) *candidates = count;
    return matches.best();
}

std::string sodaWords(const std::string& id) {
    return "https://beta-luna.douyin.com/luna/h5/seo_track?device_platform=web&track_id=" + id;
}

std::optional<Words> sodaChoose(const std::string& json) {
    std::string text;
    bool answered = false;
    Json in{json};
    const bool valid = in.members([&](const std::string& key) {
        answered = answered || key == "seo_track" || key == "lyric";
        if (key != "lyric" || !in.isObject()) return in.skip();
        return in.members([&](const std::string& inner) { return inner == "content" ? in.value(text) : in.skip(); });
    });
    if (!valid || !answered) return std::nullopt;
    Words out;
    out.instrumental = text.find("纯音乐，请欣赏") != std::string::npos;
    if (!out.instrumental) out.lines = parseLrc(text);
    return out;
}

std::string neteaseWords(const std::string& id) { return "https://music.163.com/api/song/lyric?lv=1&id=" + id; }

std::optional<Words> neteaseChoose(const std::string& json) {
    std::string code, lrc, instrumental;
    Json in{json};
    const bool valid = in.members([&](const std::string& key) {
        if (key == "code") return in.value(code);
        if (key == "pureMusic") return in.value(instrumental);
        if (key != "lrc" || !in.isObject()) return in.skip();
        return in.members([&](const std::string& inner) {
            return inner == "lyric" ? in.value(lrc) : in.skip();
        });
    });
    if (!valid || code != "200") return std::nullopt;
    Words out;
    out.instrumental = instrumental == "true" || lrc.find("纯音乐，请欣赏") != std::string::npos;
    if (!out.instrumental) out.lines = parseLrc(lrc);
    return out;
}

Result lookup(const Song& song, const Fetch& fetch, const std::atomic<bool>& stop, Answer& answer) {
    struct Source {
        const char* name;
        decltype(&neteaseSearches) searches;
        decltype(&neteaseMatches) matches;
        decltype(&neteaseWords) words;
        decltype(&neteaseChoose) choose;
    };
    static constexpr Source sources[] = {
        {"netease", neteaseSearches, neteaseMatches, neteaseWords, neteaseChoose},
        {"soda", sodaSearches, sodaMatches, sodaWords, sodaChoose},
    };
    bool failed = false, answered = false;
    std::string body;
    for (const auto& source : sources) {
        bool broken = false;
        for (const auto& search : source.searches(song)) {
            auto result = fetch(search, body, stop);
            if (result == Result::Stopped) return result;
            int count = 0;
            const auto ids = result == Result::Ok ? source.matches(body, song, &count) : std::nullopt;
            if (!ids) { broken = true; break; }
            answer.candidates += count;
            for (const auto& id : *ids) {
                result = fetch(source.words(id), body, stop);
                if (result == Result::Stopped) return result;
                auto words = result == Result::Ok ? source.choose(body) : std::nullopt;
                if (!words) { broken = true; break; }
                if (words->lines.empty() && !words->instrumental) continue;
                answer.lines = std::move(words->lines);
                if (words->instrumental) answer.why = ALLPLAY_LYRICS_INSTRUMENTAL;
                answer.source = source.name;
                return Result::Ok;
            }
            if (broken || !ids->empty()) break;
        }
        (broken ? failed : answered) = true;
    }
    for (const auto& url : searches(song)) {
        const auto result = fetch(url, body, stop);
        if (result == Result::Stopped) return result;
        if (result == Result::Failed) { failed = true; break; }
        int count = 0;
        answer.lines = choose(body, song, &count);
        answer.candidates += count;
        if (answer.lines.empty()) continue;
        answer.source = "lrclib";
        return Result::Ok;
    }
    if (failed && !answered) answer.why = ALLPLAY_LYRICS_OFFLINE;
    return failed ? Result::Failed : Result::Ok;
}

} // namespace allplay::lyrics
