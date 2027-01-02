#include "lyrics_text.h"

#include "simplified.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace allplay::lyrics {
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

namespace {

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

} // namespace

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

} // namespace allplay::lyrics
