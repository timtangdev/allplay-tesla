#include "media_card.h"
#include "media_panel_compat.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace allplay::media_panel {

namespace {
// CN-hidden ChromiumAdapter media source with allowUnauthorizedPlayback=true,
// no red heart / favorite button, preserves Audio/EQ settings, zero conflict with NetEase/QQ/Kugou.
constexpr const char* kSource = "XimalayaWeb";

constexpr uint64_t kCoverWaitMs = 800;    // the cover follows the title by 20..520 ms
constexpr uint64_t kSpareCoverMs = 2000;
constexpr uint64_t kRepeatMs = 350;       // after selecting: the source may not have been awake yet
constexpr uint64_t kWakeSettleMs = 150;   // the source takes the card shortly after WakePlayback
constexpr uint64_t kWakeIntervalMs = 5000; // never answer our own echo
constexpr uint64_t kStateRepeatMs = 60;   // lands after chromium-app's stale "loading"/"stopped"
constexpr uint64_t kProgressTickMs = 1000;

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

// Extracts string value for `"key" : "value"` tolerating arbitrary whitespace.
std::string json_extract_string(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    const auto skip_space = [&](size_t p) {
        while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
        return p;
    };
    for (size_t pos = json.find(needle); pos != std::string::npos; pos = json.find(needle, pos + needle.size())) {
        size_t p = skip_space(pos + needle.size());
        if (p >= json.size() || json[p] != ':') continue;
        p = skip_space(p + 1);
        if (p >= json.size() || json[p] != '"') continue;
        std::string val;
        for (++p; p < json.size() && json[p] != '"'; ++p) {
            if (json[p] == '\\' && p + 1 < json.size()) ++p;
            val.push_back(json[p]);
        }
        return val;
    }
    return {};
}

std::string message(const char* method, const std::string& params) {
    return std::string("{\"method\":\"") + method + "\",\"params\":{" + params + "}}";
}

std::string field(const char* key, const std::string& value) {
    return std::string("\"") + key + "\":\"" + json_escape(value) + "\"";
}

bool contains(const std::string& text, const std::string& part) {
    return !part.empty() && text.find(part) != std::string::npos;
}

bool due(uint64_t& deadline, uint64_t now) {
    if (deadline == 0 || now < deadline) return false;
    deadline = 0;
    return true;
}
} // namespace

MediaCard::MediaCard(std::string id_prefix, std::string cover_url_base, std::string placeholder_cover)
    : id_prefix_(std::move(id_prefix)), cover_url_base_(std::move(cover_url_base)),
      placeholder_(std::move(placeholder_cover)) {}

void MediaCard::set_enabled(bool enable, uint64_t now) {
    wanted_ = enable;
    apply(now);
}

void MediaCard::set_refused(bool refused, uint64_t now) {
    refused_ = refused;
    apply(now);
}

void MediaCard::apply(uint64_t now) {
    const bool enable = wanted_ && !refused_;
    if (enabled_ == enable) return;
    enabled_ = enable;
    std::fprintf(stderr, "[MediaCard] enabled=%d wanted=%d refused=%d\n", int(enable), int(wanted_), int(refused_));
    yielded_ = false;
    if (!enable) {
        if (claimed_) release(true);
    } else if (status_ == 1) {
        claim(now);
    }
}

void MediaCard::claim(uint64_t now) {
    if (!enabled_ || claimed_ || yielded_) return;
    std::fprintf(stderr, "[MediaCard] claim source=%s\n", kSource);
    claimed_ = select_ = true;
    tell_stopped_ = false;
    last_wake_ = 0;
    if (song_.title.empty()) cover_wait_until_ = now + kCoverWaitMs;
}

void MediaCard::release(bool tell_car) {
    claimed_ = select_ = refresh_ = progress_dirty_ = false;
    repeat_at_ = wake_at_ = state_at_ = progress_at_ = 0;
    shown_ = {};
    tell_stopped_ = tell_car;
}

std::optional<core::MediaKey> MediaCard::yield() {
    const bool playing = status_ == 1;
    std::fprintf(stderr, "[MediaCard] yield phone_playing=%d\n", int(playing));
    release(false);
    yielded_ = playing;
    if (playing) return core::MediaKey::Pause;
    return std::nullopt;
}

// Some players send each lyric line as the title and move the real title into the artist or album.
bool MediaCard::same_song(const Item& next) const {
    if (song_.title.empty()) return false;
    const bool same_artist = next.artist == song_.artist;
    if (next.title == song_.title && (same_artist || song_.artist.empty())) return true;
    if (same_artist && next.album == song_.album) return !next.artist.empty() || !next.album.empty();
    return contains(next.artist, song_.title) || contains(next.album, song_.title) ||
           contains(song_.artist, next.title) || contains(song_.album, next.title);
}

void MediaCard::on_now_playing(const ::allplay::NowPlaying& info, uint64_t now) {
    using Playback = ::allplay::NowPlaying::Playback;
    const int status = info.playback == Playback::Playing || info.playback == Playback::SeekForward ||
                       info.playback == Playback::SeekBackward ? 1 : info.playback == Playback::Paused ? 2 : 0;
    const bool fresh = info.hasElapsed && info.elapsedAtMs != phone_elapsed_at_;
    if (fresh) phone_elapsed_at_ = info.elapsedAtMs;
    if (!info.title.empty() || !info.artist.empty()) {
        Item next{info.title, info.artist, info.album, song_.cover};
        if (!same_song(next)) {
            const bool have_cover = spare_cover_at_ && now < spare_cover_at_ + kSpareCoverMs;
            if (!have_cover) next.cover.clear();
            cover_wait_until_ = have_cover ? 0 : now + kCoverWaitMs;
            spare_cover_at_ = 0;
            duration_ms_ = 0;
            elapsed_ms_ = 0;
            elapsed_at_ms_ = now;
            progress_dirty_ = true;
        }
        song_ = std::move(next);
    }
    if (info.durationMs != duration_ms_) {
        const bool live_changed = (duration_ms_ == 0) != (info.durationMs == 0);
        duration_ms_ = info.durationMs;
        progress_dirty_ = true;
        if (live_changed && claimed_) refresh_ = true;
    }
    if (fresh) {
        elapsed_ms_ = info.elapsedMs;
        elapsed_at_ms_ = now;
        progress_dirty_ = true;
    } else if (status_ == 1 && status != 1 && elapsed_at_ms_ > 0 && now > elapsed_at_ms_) {
        // Freeze elapsed position when pausing/stopping.
        elapsed_ms_ += uint32_t(std::min<uint64_t>(now - elapsed_at_ms_, 3600000ULL));
        if (duration_ms_ > 0 && elapsed_ms_ > duration_ms_) elapsed_ms_ = duration_ms_;
        elapsed_at_ms_ = now;
        progress_dirty_ = true;
    } else if (status_ != 1 && status == 1) {
        elapsed_at_ms_ = now;
        progress_dirty_ = true;
    }
    status_ = status;
    if (status_ != 1) yielded_ = false;
    if (status_ == 1) {
        claim(now);
        if (duration_ms_ > 0 && progress_at_ == 0) progress_at_ = now + kProgressTickMs;
    } else {
        progress_at_ = 0;
    }
}

void MediaCard::on_cover(const std::string& cover, uint64_t now) {
    if (cover == song_.cover) return;
    spare_cover_at_ = song_.cover.empty() ? 0 : now;
    song_.cover = cover;
    cover_wait_until_ = 0;
}

void MediaCard::on_session_end() {
    song_ = {};
    status_ = 0;
    duration_ms_ = 0;
    elapsed_ms_ = 0;
    elapsed_at_ms_ = 0;
    phone_elapsed_at_ = cover_wait_until_ = spare_cover_at_ = progress_at_ = 0;
    yielded_ = false;
    if (claimed_) release(true);
}

void MediaCard::on_car_connected() {
    if (claimed_) refresh_ = true;
}

std::optional<core::MediaKey> MediaCard::on_car_message(const std::string& json, uint64_t now) {
    const std::string method = json_extract_string(json, "method");
    if (method.empty() || !enabled_) return std::nullopt;
    const std::string source = json_extract_string(json, "source");
    const std::string state = json_extract_string(json, "state");
    const bool ours = source == kSource;

    if (method == "PlaybackStateReq") {
        // Never answer with the item itself: that makes QtCar ask again, forever.
        if (!shown_.title.empty()) state_at_ = now + kStateRepeatMs;
        return std::nullopt;
    }
    if (method == "WakePlayback" || method == "SleepPlayback" || method == "PlayingSourceChanged" ||
        method == "BrowsingSourceChanged" || method == "SetPlaybackState" ||
        method == "ToggleNext" || method == "TogglePrev") {
        std::fprintf(stderr, "[MediaCard] car %s source=%.40s state=%.20s claimed=%d\n", method.c_str(),
                     source.c_str(), state.c_str(), int(claimed_));
    }
    if (!claimed_) return std::nullopt;

    if (method == "SleepPlayback" && ours) { // the user picked another source in the car
        return yield();
    } else if (method == "WakePlayback" && (ours || source.empty())) {
        if (last_wake_ == 0 || now >= last_wake_ + kWakeIntervalMs) {
            last_wake_ = now;
            wake_at_ = now + kWakeSettleMs;
        }
    } else if (method == "SeekToTime") {
        seek_back_ = true;
    } else if (method == "ToggleNext" || method == "toggleNext" || method == "SkipForward") {
        return core::MediaKey::NextTrack;
    } else if (method == "TogglePrev" || method == "togglePrev" || method == "SkipBackward") {
        return core::MediaKey::PreviousTrack;
    } else if (method == "SetPlaybackState") {
        if (ours && state == "play") {
            if (status_ != 1) return core::MediaKey::Play;
            return std::nullopt;
        }
        if (ours && (state == "pause" || state == "stop")) {
            if (status_ == 1) return core::MediaKey::Pause;
            return std::nullopt;
        }
        if (!ours && !source.empty() && state == "play") return yield();
    } else if (method == "togglePlay" || method == "TogglePlay") {
        return core::MediaKey::Play;
    } else if (method == "togglePause" || method == "TogglePause") {
        return core::MediaKey::Pause;
    }
    return std::nullopt;
}

std::string MediaCard::state_message() const {
    const char* state = !claimed_ ? "stopped" : status_ == 1 ? "playing" : status_ == 2 ? "paused" : "stopped";
    return message("PlaybackStateResp", field("source", kSource) + "," + field("state", state));
}

std::string MediaCard::progress_message(uint64_t now, uint32_t* out_cur, uint32_t* out_dur) const {
    const uint32_t dur_sec = duration_ms_ / 1000;
    uint64_t cur_ms = elapsed_ms_;
    if (status_ == 1 && elapsed_at_ms_ > 0 && now > elapsed_at_ms_) {
        cur_ms += (now - elapsed_at_ms_);
    }
    if (duration_ms_ > 0 && cur_ms > duration_ms_) cur_ms = duration_ms_;
    const uint32_t cur_sec = dur_sec > 0 ? uint32_t(cur_ms / 1000) : 0;
    if (out_cur) *out_cur = cur_sec;
    if (out_dur) *out_dur = dur_sec;
    return message("PlaybackTimeDidChange",
                   "\"current\":" + std::to_string(cur_sec) + ",\"duration\":" + std::to_string(dur_sec));
}

std::vector<std::string> MediaCard::poll(uint64_t now) {
    std::vector<std::string> out;
    if (!claimed_) {
        if (tell_stopped_) out.push_back(state_message());
        tell_stopped_ = false;
        return out;
    }
    uint32_t cur_sec = 0, dur_sec = 0;
    const std::string progress_msg = progress_message(now, &cur_sec, &dur_sec);
    const bool woken = due(wake_at_, now), repeat = due(repeat_at_, now),
               state_due = due(state_at_, now), progress_due = due(progress_at_, now);
    if (std::exchange(seek_back_, false)) out.push_back(progress_msg);

    // A new song replaces the old one together with its cover, or without one if none comes.
    due(cover_wait_until_, now);
    Item next = shown_;
    if (cover_wait_until_ == 0) {
        next = song_;
        if (next.title.empty()) next.title = "CarPlay";
        if (next.cover.empty()) next.cover = placeholder_;
    }
    if (next.title.empty()) return out;

    const bool selecting = std::exchange(select_, false);
    const bool new_item = std::exchange(refresh_, false) || selecting || woken || next.cover != shown_.cover;
    if (new_item) ++item_no_;
    const std::string id = id_prefix_ + "-" + std::to_string(item_no_);
    if (woken) repeat_at_ = 0;
    if (selecting) {
        out.push_back(message("MediaItemSelected", field("source", kSource) + "," + field("id", id) +
                                                       ",\"containerId\":\"carplay\",\"type\":\"song\""));
        repeat_at_ = now + kRepeatMs;
    }
    const bool full = new_item || repeat;
    const bool is_live = (dur_sec == 0);
    if (full || !(next == shown_)) {
        const std::string item = field("source", kSource) + "," + field("id", id) + "," +
                                 field("songName", next.title) + "," + field("artistName", next.artist) + "," +
                                 field("albumName", next.album) +
                                 ",\"isInLibrary\":false,\"isLive\":" + std::string(is_live ? "true" : "false") +
                                 ",\"contentType\":\"song\"," +
                                 field("artUri", cover_url_base_ + next.cover);
        out.push_back(message("NowPlayingItemWillChange", item));
        out.push_back(message("NowPlayingItemDidChange", item));
        out.push_back(state_message());
        state_at_ = now + kStateRepeatMs;
    } else if (state_due || status_ != shown_status_) {
        out.push_back(state_message());
    }
    if (full) {
        std::fprintf(stderr, "[MediaCard] update reason=%s cover=%d\n",
                     selecting ? "claim" : woken ? "wake" : repeat ? "repeat" : "song",
                     int(next.cover != placeholder_));
        out.push_back(progress_msg);
        last_sent_cur_ = cur_sec;
        last_sent_dur_ = dur_sec;
        progress_dirty_ = false;
        out.push_back(message("UpdateAllowedPlayerControls",
                              "\"next\":true,\"previous\":true,\"seek\":false,"
                              "\"shuffle\":false,\"repeat\":false,\"vocals\":false,\"lyrics\":false"));
        out.push_back(message("UpdatePlayerControls",
                              "\"controls\":{\"play_pause\":1,\"prev\":1,\"next\":1,"
                              "\"favorite\":0,\"thumbs_up_np\":0,\"thumbs_down_np\":0,"
                              "\"forward_back_15s\":0,\"start_radio\":0,\"channel_up\":0,\"channel_down\":0}"));
    } else if (progress_dirty_ || (progress_due && (cur_sec != last_sent_cur_ || dur_sec != last_sent_dur_))) {
        out.push_back(progress_msg);
        last_sent_cur_ = cur_sec;
        last_sent_dur_ = dur_sec;
        progress_dirty_ = false;
    }
    if (status_ == 1 && dur_sec > 0) {
        if (progress_at_ == 0) progress_at_ = now + kProgressTickMs;
    } else {
        progress_at_ = 0;
    }
    shown_ = std::move(next);
    shown_status_ = status_;
    return out;
}

uint64_t MediaCard::next_deadline() const {
    if (!claimed_) return 0;
    uint64_t next = 0;
    const auto add = [&](uint64_t t) {
        if (t != 0 && (next == 0 || t < next)) next = t;
    };
    add(repeat_at_);
    add(wake_at_);
    add(state_at_);
    add(cover_wait_until_);
    add(progress_at_);
    return next;
}

} // namespace allplay::media_panel
