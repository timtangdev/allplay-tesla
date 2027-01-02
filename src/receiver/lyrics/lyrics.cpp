#include "lyrics_text.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace allplay::lyrics {
namespace {

constexpr uint64_t kPauseHideMs = 5000;
constexpr uint64_t kNoticeMs = 4000;      // how long the sign for "no lyrics" stays
constexpr int64_t kHoldMs = 700;          // how long the phone's line holds back the clock
constexpr int64_t kEstimateHoldMs = 2500; // the same before a line with an estimated time
constexpr int64_t kSearchMs = 15000;      // a chorus repeats: only match lines close by
constexpr int64_t kMaxOffsetMs = 8000;

} // namespace

void Engine::clear() { *this = {}; }

void Engine::update(const Report& now, uint64_t ms) {
    const bool newTitle = now.title != now_.title, newArtist = now.artist != now_.artist;
    const bool wasPlaying = playing_;
    playing_ = now.playing;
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
