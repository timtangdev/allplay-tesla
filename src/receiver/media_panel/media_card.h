#pragma once

// From taylorosie13/allplay-tesla (MIT).

#include "now_playing.h"
#include "port/control.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace allplay::media_panel {

// What the car's left media card should show, and the ChromiumAdapter messages that get it there.
// No threads, sockets or clock of its own: feed it events, then send what poll() returns.
//
// The card is only claimed while the phone plays music, so the car's own player and CarPlay
// navigation coexist. Once the car switches to another source the claim is given up, and is only
// made again after the phone was seen not playing: the phone needs a moment to obey the pause, and
// must not take the card straight back.
class MediaCard {
public:
    enum class State { Off, Idle, Owns, Yielded };
    // Item ids start with `id_prefix`, which must differ between runs of the program: QtCar does
    // not load the cover of an item whose id it is already showing.
    MediaCard(std::string id_prefix, std::string cover_url_base, std::string placeholder_cover);

    void set_enabled(bool enable, uint64_t now);
    // The car refuses streaming sources, ours among them: it would stop the source and show a
    // notice after every title. Leave the card alone until that is over.
    void set_refused(bool refused, uint64_t now);
    bool has_song() const { return !song_.title.empty(); }
    State state() const {
        return !enabled_ ? State::Off : claimed_ ? State::Owns : yielded_ ? State::Yielded : State::Idle;
    }

    // The phone
    void on_now_playing(const ::allplay::NowPlaying& info, uint64_t now);
    void on_cover(const std::string& cover, uint64_t now);
    void on_session_end();

    // The car
    void on_car_connected(); // nothing sent earlier can be relied on
    std::optional<core::MediaKey> on_car_message(const std::string& json, uint64_t now);

    std::vector<std::string> poll(uint64_t now);
    uint64_t next_deadline() const; // when to poll again without a new event; 0 = never

private:
    struct Item {
        std::string title;
        std::string artist;
        std::string album;
        std::string cover;
        bool operator==(const Item& o) const {
            return title == o.title && artist == o.artist && album == o.album && cover == o.cover;
        }
    };

    void apply(uint64_t now);
    void claim(uint64_t now);
    void release(bool tell_car);
    std::optional<core::MediaKey> yield();
    bool same_song(const Item& next) const;
    std::string state_message() const;
    std::string progress_message(uint64_t now, uint32_t* out_cur = nullptr, uint32_t* out_dur = nullptr) const;

    const std::string id_prefix_;
    const std::string cover_url_base_;
    const std::string placeholder_;

    // The phone's side
    Item song_; // empty cover = not received yet
    int status_ = 0; // 0 stopped, 1 playing, 2 paused
    uint64_t phone_elapsed_at_ = 0; // newest position the phone reported
    uint32_t duration_ms_ = 0;
    uint32_t elapsed_ms_ = 0;
    uint64_t elapsed_at_ms_ = 0;
    uint64_t cover_wait_until_ = 0; // the song is held back for its cover; 0 = ready
    uint64_t spare_cover_at_ = 0; // a second cover came for this song: it may be the next song's

    // The card
    bool wanted_ = true, refused_ = false;
    bool enabled_ = true; // wanted and not refused
    bool claimed_ = false;
    bool yielded_ = false;
    bool select_ = false;
    bool refresh_ = false;
    bool tell_stopped_ = false;
    bool seek_back_ = false;
    bool progress_dirty_ = false;
    Item shown_; // empty title = nothing yet
    int shown_status_ = 0;
    uint32_t last_sent_cur_ = 0;
    uint32_t last_sent_dur_ = 0;
    uint64_t item_no_ = 0;
    uint64_t repeat_at_ = 0;
    uint64_t wake_at_ = 0;
    uint64_t last_wake_ = 0;
    uint64_t state_at_ = 0;
    uint64_t progress_at_ = 0;
};

} // namespace allplay::media_panel
