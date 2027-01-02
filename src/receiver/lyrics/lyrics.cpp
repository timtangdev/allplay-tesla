#include "lyrics.h"

#include "simplified.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <iterator>
#include <map>
#include <utility>

namespace allplay::lyrics {
namespace {

constexpr uint64_t kPauseHideMs = 5000;
constexpr uint64_t kNoticeMs = 4000;      // how long the sign for "no lyrics" stays
constexpr int64_t kHoldMs = 700;          // how long the phone's line holds back the clock
constexpr int64_t kEstimateHoldMs = 2500; // the same before a line with an estimated time
constexpr int64_t kSearchMs = 15000;      // a chorus repeats: only match lines close by
constexpr int64_t kMaxOffsetMs = 8000;
constexpr double kMaxLengthDifference = 3.0;

char32_t next(const std::string& s, size_t& i) {
    const auto at = [&](size_t k) { return k < s.size() ? uint8_t(s[k]) : 0; };
    const uint8_t c = at(i);
    const int extra = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
    if (extra < 0) { ++i; return 0xfffd; }
    char32_t v = extra ? c & (0x3f >> extra) : c;
    for (int k = 1; k <= extra; ++k) {
        if ((at(i + k) & 0xc0) != 0x80) { ++i; return 0xfffd; }
        v = v << 6 | (at(i + k) & 0x3f);
    }
    i += size_t(extra) + 1;
    return v;
}

void append(std::string& s, char32_t c) {
    if (c < 0x80) s += char(c);
    else if (c < 0x800) { s += char(0xc0 | c >> 6); s += char(0x80 | (c & 0x3f)); }
    else if (c < 0x10000) {
        s += char(0xe0 | c >> 12); s += char(0x80 | (c >> 6 & 0x3f)); s += char(0x80 | (c & 0x3f));
    } else {
        s += char(0xf0 | c >> 18); s += char(0x80 | (c >> 12 & 0x3f));
        s += char(0x80 | (c >> 6 & 0x3f)); s += char(0x80 | (c & 0x3f));
    }
}

std::u32string decode(const std::string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) out += next(s, i);
    return out;
}

std::string encode(const std::u32string& s) {
    std::string out;
    for (const char32_t c : s) append(out, c);
    return out;
}

bool han(char32_t c) { return (c >= 0x4e00 && c <= 0x9fff) || (c >= 0x3400 && c <= 0x4dbf); }
bool kanaOrHangul(char32_t c) {
    return (c >= 0x3041 && c <= 0x30ff && c != 0x30fb) || (c >= 0xac00 && c <= 0xd7af) ||
           (c >= 0x1100 && c <= 0x11ff);
}
bool space(char32_t c) { return c == ' ' || c == '\t' || c == 0xa0 || c == 0x3000 || c == '\r'; }

char32_t simple(char32_t c) {
    const auto* end = std::end(traditional) - 1;
    const auto* at = std::lower_bound(traditional, end, c, [](char16_t a, char32_t b) { return uint32_t(a) < uint32_t(b); });
    return at != end && char32_t(*at) == c ? char32_t(simplified[at - traditional]) : c;
}

std::string trim(const std::string& s) {
    auto text = decode(s);
    while (!text.empty() && space(text.back())) text.pop_back();
    size_t i = 0;
    while (i < text.size() && space(text[i])) ++i;
    return encode(text.substr(i));
}

// "Song (Live)" and "Song【伴奏】" without the part in brackets.
std::string bare(const std::string& title) {
    std::u32string out;
    int depth = 0;
    for (const char32_t c : decode(title)) {
        if (c == '(' || c == '[' || c == 0xff08 || c == 0x3010 || c == 0x300a) ++depth;
        else if ((c == ')' || c == ']' || c == 0xff09 || c == 0x3011 || c == 0x300b) && depth) --depth;
        else if (!depth) out += c;
    }
    return trim(encode(out));
}

std::vector<std::string> artists(const std::string& artist) {
    std::vector<std::string> out;
    std::u32string part;
    const auto flush = [&] {
        auto name = trim(encode(part));
        if (!name.empty()) out.push_back(std::move(name));
        part.clear();
    };
    for (const char32_t c : decode(artist)) {
        if (c == '/' || c == ',' || c == ';' || c == '&' || c == 0x3001 || c == 0xff0c || c == 0xff0f || c == 0xff1b)
            flush();
        else part += c;
    }
    flush();
    return out;
}

// "song · artist". `certain` needs spaces: names such as 迈克尔·杰克逊 have a dot, too.
bool split(const std::string& text, std::string& left, std::string& right, bool& certain) {
    const auto s = decode(text);
    const auto dot = [](char32_t c) { return c == 0xb7 || c == 0x2022 || c == 0x2027 || c == 0x30fb || c == 0xff65; };
    for (const bool spaced : {true, false}) {
        for (size_t i = s.size(); i-- > 1;) {
            if (i + 1 >= s.size()) continue;
            // A bare hyphen can be part of a name. Only split spaced dashes.
            const bool dash = s[i] == '-' || s[i] == 0x2013 || s[i] == 0x2014 || s[i] == '|';
            if (!dot(s[i]) && !(dash && spaced)) continue;
            if (spaced && !(space(s[i-1]) && space(s[i+1]))) continue;
            left = trim(encode(s.substr(0, i)));
            right = trim(encode(s.substr(i + 1)));
            certain = spaced && !dash;
            return !left.empty() && !right.empty();
        }
    }
    return false;
}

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

// Without the "<0,210,0>" before each word. Other angle brackets stay.
std::string withoutTimes(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '<') {
            const size_t end = text.find_first_not_of("0123456789,", i + 1);
            if (end != std::string::npos && end > i + 1 && text[end] == '>') { i = end + 1; continue; }
        }
        out += text[i++];
    }
    return out;
}

// "作词 : 某某", "Produced by: ...". A colon alone is no proof, people sing those.
bool credit(const std::string& line) {
    const auto text = decode(line);
    size_t colon = 0;
    while (colon < text.size() && text[colon] != ':' && text[colon] != 0xff1a) ++colon;
    if (colon == text.size() || colon > 24) return false;
    const auto role = normalize(encode(text.substr(0, colon)));
    for (const char* whole : {"词", "曲", "唱", "编", "鼓", "op", "sp", "vocal", "vocals", "drums", "bass", "strings"})
        if (role == whole) return true;
    for (const char* part : {"作词", "作曲", "编曲", "填词", "谱曲", "制作", "监制", "录音", "混音", "母带", "吉他",
                             "贝斯", "贝司", "键盘", "钢琴", "和声", "和音", "弦乐", "配唱", "企划", "统筹", "出品",
                             "发行", "策划", "营销", "推广", "原唱", "翻唱", "演唱", "提琴", "版权", "工作室",
                             "lyricsby", "composedby", "producedby", "writtenby", "arrangedby", "mixedby",
                             "masteredby", "recordedby", "producer", "lyricist", "composer", "arranger",
                             "engineer", "publisher", "guitar", "keyboard", "programming"})
        if (role.find(part) != std::string::npos) return true;
    return false;
}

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

std::string simplify(const std::string& text) {
    auto s = decode(text);
    if (std::any_of(s.begin(), s.end(), kanaOrHangul)) return text;
    for (auto& c : s) c = simple(c);
    return encode(s);
}

std::string normalize(const std::string& text) {
    std::u32string out;
    for (char32_t c : decode(text)) {
        if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0; // full width
        if (c < 0x80 ? !std::isalnum(int(c)) : c == 0xa0 || c == 0xb7 || (c >= 0x2000 && c <= 0x206f) ||
            (c >= 0x3000 && c <= 0x303f) || c == 0x30fb || c >= 0xff5f) continue;
        out += c < 0x80 ? char32_t(std::tolower(int(c))) : simple(c);
    }
    return encode(out);
}

std::vector<Line> parseLrc(const std::string& lrc) {
    std::vector<Line> raw;
    for (size_t at = 0; at < lrc.size();) {
        size_t end = lrc.find('\n', at);
        if (end == std::string::npos) end = lrc.size();
        const std::string row = lrc.substr(at, end - at);
        at = end + 1;
        std::vector<uint32_t> times;
        bool words = false;
        size_t i = 0;
        while (i < row.size() && row[i] == '[') {
            const size_t close = row.find(']', i);
            if (close == std::string::npos) break;
            char* rest = nullptr;
            const long minutes = std::strtol(row.c_str() + i + 1, &rest, 10);
            if (rest == row.c_str() + i + 1) break;
            if (*rest == ',' && times.empty() && minutes >= 0 && minutes < 36000000) { // [start,length]<0,210,0>word...
                std::strtol(rest + 1, &rest, 10);
                if (rest != row.c_str() + close) break;
                times.push_back(uint32_t(minutes));
                words = true;
                i = close + 1;
                break;
            }
            if (*rest != ':') break; // [ar:...]
            const double seconds = std::strtod(rest + 1, &rest);
            if (rest != row.c_str() + close || minutes < 0 || minutes > 600 || seconds < 0 || seconds >= 60) break;
            times.push_back(uint32_t(std::lround((double(minutes) * 60 + seconds) * 1000)));
            i = close + 1;
            while (i < row.size() && row[i] == ' ') ++i;
        }
        const auto text = simplify(trim(words ? withoutTimes(row.substr(i)) : row.substr(i)));
        if (!times.empty() && credit(text)) continue;
        for (const auto ms : times) raw.push_back({ms, text, true});
    }
    std::stable_sort(raw.begin(), raw.end(), [](const Line& a, const Line& b) { return a.ms < b.ms; });

    std::vector<Line> out;
    for (size_t n = 0; n < raw.size(); ++n) {
        const uint32_t until = n + 1 < raw.size() ? raw[n+1].ms : raw[n].ms + 5000;
        if (raw[n].text.empty()) { // an interlude, unless it is short
            if (!out.empty() && n + 1 < raw.size() && until - raw[n].ms >= 6000) out.push_back(raw[n]);
            continue;
        }
        // Players show "first half second half" as two lines. Only cut between Chinese characters.
        const auto text = decode(raw[n].text);
        std::vector<std::u32string> parts(1);
        for (size_t i = 0; i < text.size(); ++i) {
            if (space(text[i]) && i && han(text[i-1])) {
                size_t k = i;
                while (k < text.size() && space(text[k])) ++k;
                if (k < text.size() && han(text[k])) {
                    parts.emplace_back();
                    i = k - 1;
                    continue;
                }
            }
            parts.back() += text[i];
        }
        size_t total = 0, before = 0;
        for (const auto& p : parts) total += p.size();
        const double span = std::min<double>(until - raw[n].ms, double(total) * 600);
        for (size_t p = 0; p < parts.size(); ++p) {
            out.push_back({raw[n].ms + uint32_t(span * double(before) / double(total)), encode(parts[p]), p == 0});
            before += parts[p].size();
        }
    }
    return out;
}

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

void Engine::clear() { *this = {}; }

void Engine::update(const NowPlaying& now, uint64_t ms) {
    const bool newTitle = now.title != now_.title, newArtist = now.artist != now_.artist;
    const bool wasPlaying = playing_;
    playing_ = now.playback == NowPlaying::Playback::Playing;
    if (wasPlaying && !playing_) {
        pausedAt_ = ms;
        if (hasElapsed_) { elapsedMs_ += uint32_t(ms - elapsedAt_); elapsedAt_ = ms; }
    } else if (!wasPlaying && playing_) elapsedAt_ = ms;

    const bool first = song_.title.empty();
    const bool albumChanged = now.album != now_.album;
    const bool sameLength = now.durationMs && durationMs_ && std::llabs(int64_t(now.durationMs) - durationMs_) <= 3000;
    const bool otherId = now.trackId && now_.trackId && now.trackId != now_.trackId;
    // A number that changes with every line while the song goes on is not a new song.
    const bool lineId = otherId && newTitle && !newArtist && !albumChanged && !now.artist.empty() && sameLength &&
        now.hasElapsed && now.elapsedMs >= 2000 && now.elapsedMs > titleElapsedMs_;
    const bool newId = otherId && !lineId;
    const bool newApp = !now.app.empty() && !now_.app.empty() && now.app != now_.app;
    const bool newLength = now.durationMs && durationMs_ && !sameLength;
    const bool restarted = newTitle && now.hasElapsed && now.elapsedAtMs != now_.elapsedAtMs &&
        now.elapsedMs < 2000 && hasElapsed_ && elapsedMs_ > 5000;
    // "song · artist" names the song, whatever else changes: a seek to the start
    // or a length that comes late is no other song. Without that a late length
    // can also mean that a title was taken for a line.
    const bool named = format_ == Format::Combined && !newArtist && !newApp;
    const bool boundary = !named && (newId || newApp || restarted ||
        (newLength && (newTitle || newArtist || format_ != Format::Plain)));
    if (newTitle || newArtist || albumChanged || otherId || newApp) {
        // What changed together, to learn how a player reports its lines. Never the texts.
        std::fprintf(stderr, "[Lyrics] report title=%d artist=%d album=%d id=%d app=%d length=%d has=%d%d%d%d at=%u "
                     "artistIsSong=%d albumIsArtist=%d\n", newTitle, newArtist, albumChanged, otherId, newApp, newLength,
                     !now.title.empty(), !now.artist.empty(), !now.album.empty(), now.trackId != 0,
                     now.hasElapsed ? now.elapsedMs : 0, !first && now.artist == song_.title,
                     !first && !now.album.empty() && now.album == song_.artist);
    }
    if (newTitle || newArtist || boundary || (albumChanged && format_ == Format::Shifted)) {
        if (newTitle) {
            lastTitleMs_ = titleSince_ ? ms - titleSince_ : 0;
            titleSince_ = ms;
        }
        std::string left, right;
        bool certain = false;
        const bool both = split(now.artist, left, right, certain);
        const bool netease = now.app.find("网易云") != std::string::npos ||
            normalize(now.app).find("netease") != std::string::npos;
        const bool sameId = now.trackId && (now.trackId == now_.trackId || lineId);
        const bool advancing = now.hasElapsed && now_.hasElapsed && now.elapsedMs > titleElapsedMs_ &&
            now.elapsedMs >= 2000 && now.durationMs && durationMs_;
        // Position reports can arrive in a separate iAP2 update before the title.
        if (newTitle || boundary) titleElapsedMs_ = now.elapsedMs;
        const bool continuous = !first && !boundary && (sameId || advancing);
        const bool repeated = !newArtist && newTitle && !boundary && !now_.title.empty();
        const bool stableFields = repeated && !albumChanged && !now.artist.empty();
        const auto key = normalize(now.title);
        bool knownLine = false;
        if (stableFields && hasElapsed_ && !key.empty()) {
            const auto at = position(ms);
            for (size_t i = 0; i < keys_.size(); ++i) {
                if (keys_[i] == key && std::llabs(int64_t(lines_[i].ms) - at) <= kSearchMs) {
                    knownLine = true;
                    break;
                }
            }
        }
        const Format previous = format_;
        Format next = Format::Plain;
        Song song{now.title, now.artist};
        if (both && (certain || (repeated && (continuous || !now.trackId)) ||
                     (!boundary && !newArtist && previous == Format::Combined) ||
                     (continuous && right == song_.title && left == song_.artist))) {
            // Prefer the order proved by an earlier normal title or the album field.
            if (!boundary && right == song_.title && left == song_.artist) std::swap(left, right);
            song = {left, right};
            next = Format::Combined;
        } else if (continuous && newArtist && now.artist == song_.title &&
                   (now.album == song_.artist || sameId)) {
            song = song_; // the phone moved the known title into artist
            next = Format::Retained;
        } else if (stableFields && (previous == Format::Retained ||
                   (continuous && (knownLine || (sameId && !lines_.empty()))))) {
            song = song_;
            next = Format::Retained;
        } else if (!newArtist && !boundary && (previous == Format::Shifted ||
                   (stableFields && continuous && (netease || (!now.album.empty() && sameId))))) {
            // Cold start in car-lyrics mode: title changes, artist and album stay put.
            // With no artist to search for, still show the phone's own lines.
            song = {now.artist, now.album};
            next = Format::Shifted;
        }
        const bool changed = !(song == song_) || boundary;
        if (next != previous || boundary) {
            const char* names[] = {"plain", "combined", "shifted", "retained"};
            std::fprintf(stderr, "[Lyrics] format=%s idChanged=%d lengthChanged=%d restart=%d album=%d\n",
                         names[int(next)], newId, newLength, restarted, !now.album.empty());
        }
        format_ = next;
        if (changed) {
            song_ = song;
            asked_ = false;
            lines_.clear();
            keys_.clear();
            offset_ = 0;
            matched_ = -1;
            sung_.clear();
            before_.fill({});
            answer_ = 0;
            durationMs_ = 0;
            hasElapsed_ = false;
            const bool uncertain = both || netease || (lastTitleMs_ && lastTitleMs_ < 20000);
            askAt_ = ms + (next != Format::Plain ? 0 : uncertain ? 6000 : 1000);
            if (stableFields && previous == Format::Plain && next != Format::Plain &&
                normalize(now_.title) != normalize(song.title) && !credit(now_.title))
                sung_ = simplify(trim(now_.title));
        }
    }
    if (newLength && durationMs_ && !boundary) {
        // The length of a new song can follow its name. Look again with the right one.
        asked_ = false;
        answer_ = 0;
        lines_.clear();
        keys_.clear();
        matched_ = -1;
    }
    if (now.durationMs) durationMs_ = now.durationMs;
    // The position can follow the name. An old one still belongs to the previous song.
    const bool recent = first || now.elapsedAtMs + 2000 >= ms;
    if (now.hasElapsed && (now.elapsedAtMs != now_.elapsedAtMs || (!hasElapsed_ && recent))) {
        elapsedMs_ = now.elapsedMs;
        elapsedAt_ = now.elapsedAtMs ? now.elapsedAtMs : ms;
        const bool jumped = !hasElapsed_;
        hasElapsed_ = true;
        // After a seek the last line says nothing about the new place.
        if (!jumped && matched_ >= 0 && std::llabs(position(ms) - int64_t(lines_[size_t(matched_)].ms)) > kSearchMs)
            matched_ = -1;
    }
    now_ = now;
    if (format_ != Format::Plain && (newTitle || (newArtist && !boundary)) && !now.title.empty() &&
        normalize(now.title) != normalize(song_.title) && !credit(now.title)) {
        if (!sung_.empty()) {
            std::move_backward(before_.begin(), before_.end() - 1, before_.end());
            before_[0] = std::move(sung_);
        }
        sung_ = simplify(trim(now.title));
        follow(ms);
    }
}

// Find the phone's line in the lyrics, close to where the clock is.
void Engine::follow(uint64_t ms) {
    if (lines_.empty() || sung_.empty()) return;
    const auto key = normalize(sung_);
    if (key.empty()) return;
    const int64_t at = hasElapsed_ ? position(ms) : matched_ >= 0 ? int64_t(lines_[size_t(matched_)].ms) : 0;
    int best = -1;
    int64_t bestScore = 0;
    for (size_t i = 0; i < lines_.size(); ++i) {
        const auto& mine = keys_[i];
        if (mine.empty()) continue;
        const bool same = mine == key;
        const size_t shorter = std::min(mine.size(), key.size());
        if (!same && (shorter < 9 || (mine.find(key) == std::string::npos && key.find(mine) == std::string::npos)))
            continue;
        int64_t away = std::llabs(int64_t(lines_[i].ms) - at);
        if (hasElapsed_ && away > kSearchMs) continue;
        if (!hasElapsed_ && int(i) < matched_) away += 60000; // songs go forward
        const int64_t score = away + (same ? 0 : 3000);
        if (best < 0 || score < bestScore) {
            best = int(i);
            bestScore = score;
        }
    }
    matched_ = best;
    if (best < 0 || !hasElapsed_ || !lines_[size_t(best)].exact) return;
    const int64_t offset = offset_ + int64_t(lines_[size_t(best)].ms) - at;
    if (std::llabs(offset) <= kMaxOffsetMs) offset_ = offset;
}

int64_t Engine::position(uint64_t ms) const {
    int64_t at = elapsedMs_;
    if (playing_ && ms > elapsedAt_) at += int64_t(ms - elapsedAt_);
    return at + offset_;
}

int Engine::indexAt(int64_t position) const {
    const auto next = std::upper_bound(lines_.begin(), lines_.end(), position,
                                       [](int64_t at, const Line& l) { return at < int64_t(l.ms); });
    return int(next - lines_.begin()) - 1;
}

std::optional<Song> Engine::wanted(uint64_t ms) {
    if (asked_ || !playing_ || song_.title.empty() || song_.artist.empty() || !durationMs_ || ms < askAt_)
        return std::nullopt;
    asked_ = true;
    answer_ = ALLPLAY_LYRICS_SEARCHING;
    auto song = song_;
    song.durationMs = durationMs_;
    return song;
}

void Engine::found(const Song& song, std::vector<Line> lines, uint64_t ms, int why) {
    if (!(song == song_) || (song.durationMs && std::llabs(int64_t(song.durationMs) - durationMs_) > 3000))
        return; // the phone moved on; ignore small corrections to the running time
    answer_ = why;
    answerAt_ = ms;
    lines_ = std::move(lines);
    keys_.clear();
    for (const auto& l : lines_) keys_.push_back(normalize(l.text));
    matched_ = -1;
    offset_ = 0;
    // The phone's line may be seconds old, so it gives the place but not the offset.
    if (format_ != Format::Plain && !sung_.empty() && titleSince_) follow(titleSince_);
}

Shown Engine::lines(uint64_t ms, int delayMs) const {
    if (!playing_ && (!pausedAt_ || ms >= pausedAt_ + kPauseHideMs)) return {};
    constexpr int middle = ALLPLAY_LYRICS_AROUND;
    Shown out;
    out.song = song_.title + " · " + song_.artist;
    if (lines_.empty() || (!hasElapsed_ && matched_ < 0)) {
        const bool phone = format_ != Format::Plain && !sung_.empty();
        if (phone) {
            out.lines.back() = sung_;
            for (size_t i = 0; i < before_.size(); ++i) out.lines[before_.size() - 1 - i] = before_[i];
        }
        const bool none = lines_.empty() && answer_ && answer_ != ALLPLAY_LYRICS_SEARCHING;
        if (lines_.empty() && (answer_ == ALLPLAY_LYRICS_SEARCHING || (none && ms < answerAt_ + kNoticeMs)))
            out.state = answer_;
        else if (phone) out.state = ALLPLAY_LYRICS_PHONE;
        else if (none) out.state = ALLPLAY_LYRICS_QUIET;
        else return {};
        return out;
    }
    int index = matched_;
    if (hasElapsed_) {
        const int64_t at = position(ms) - delayMs;
        index = indexAt(at);
        // The phone knows better than the clock, but it must not stop the lyrics.
        if (!delayMs && matched_ >= 0 && index != matched_) {
            const auto next = size_t(matched_) + 1;
            if (index < matched_ && int64_t(lines_[size_t(matched_)].ms) - at < kSearchMs) index = matched_;
            else if (index > matched_ && next < lines_.size() &&
                     at < int64_t(lines_[next].ms) + (lines_[next].exact ? kHoldMs : kEstimateHoldMs))
                index = matched_;
        }
    }
    const auto text = [&](int i) -> std::string {
        if (i < 0 || size_t(i) >= lines_.size()) return {};
        return lines_[size_t(i)].text.empty() ? "♪" : lines_[size_t(i)].text;
    };
    out.state = ALLPLAY_LYRICS_TIMED;
    for (int i = -middle; i <= middle; ++i) out.lines[size_t(middle + i)] = text(index + i);
    if (index < 0) out.lines[middle] = out.song;
    return out;
}

} // namespace allplay::lyrics
