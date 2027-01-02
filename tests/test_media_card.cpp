// What the car's media card is told, and who owns it, without sockets or a clock.
#include "media_panel/media_card.h"

#include <cstdio>
#include <cstdlib>

#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "media card test failed on line %d: %s\n", __LINE__, #test); \
    std::abort(); \
} } while (false)

namespace {
using allplay::NowPlaying;
using allplay::media_panel::MediaCard;
using core::MediaKey;
using State = MediaCard::State;
using Playback = NowPlaying::Playback;

struct Car {
    MediaCard card{"id", "http://car/", "none.jpg"};
    uint64_t now = 1000;
    std::string sent;
    unsigned messages = 0;

    // Runs the card for a while, as its thread would.
    void run(uint64_t ms = 0) {
        sent.clear();
        messages = 0;
        for (const auto end = now + ms;;) {
            for (const auto& m : card.poll(now)) { sent += m + "\n"; ++messages; }
            const auto next = card.next_deadline();
            if (!next || next > end) { now = end; return; }
            CHECK(next >= now);
            now = next;
        }
    }
    bool has(const char* text) const { return sent.find(text) != std::string::npos; }
    unsigned count(const std::string& text) const {
        unsigned n = 0;
        for (size_t at = 0; (at = sent.find(text, at)) != std::string::npos; at += text.size()) ++n;
        return n;
    }
    std::optional<MediaKey> says(const char* method, const char* source = "XimalayaWeb", const char* state = "") {
        return card.on_car_message(std::string("{\"method\" : \"") + method + "\", \"params\": {\"source\": \"" +
                                   source + "\", \"state\":\"" + state + "\"}}", now);
    }
};

NowPlaying song(const char* title, const char* artist, Playback playback = Playback::Playing)
{
    NowPlaying n;
    n.title = title;
    n.artist = artist;
    n.durationMs = 200000;
    n.playback = playback;
    return n;
}

void shows()
{
    Car c;
    // A paused phone leaves the car's own player alone.
    c.card.on_now_playing(song("one", "x", Playback::Paused), c.now);
    c.run(3000);
    CHECK(c.card.state() == State::Idle && c.sent.empty());

    // The song waits for its cover, so the card never flickers.
    c.card.on_now_playing(song("o\"ne", "w"), c.now);
    c.run(300);
    CHECK(c.card.state() == State::Owns && !c.has("songName"));
    c.card.on_cover("one.jpg", c.now);
    c.run(50);
    CHECK(c.count("MediaItemSelected") == 1 && c.has("\"songName\":\"o\\\"ne\"") && c.has("http://car/one.jpg"));
    CHECK(c.has("\"state\":\"playing\"") && c.has("\"duration\":200") && c.has("\"seek\":false"));
    c.run(3000);
    CHECK(!c.has("MediaItemSelected") && c.has("PlaybackTimeDidChange"));

    // No cover at all: the default one after a moment.
    c.card.on_now_playing(song("two", "y"), c.now);
    c.run(700);
    CHECK(!c.has("two"));
    c.run(200);
    CHECK(c.has("\"songName\":\"two\"") && c.has("none.jpg"));
    // It still comes late.
    c.card.on_cover("two.jpg", c.now);
    c.run();
    CHECK(c.has("two.jpg"));
    // The next cover ahead of its title belongs to the next song.
    c.card.on_cover("three.jpg", c.now);
    c.run();
    c.card.on_now_playing(song("three", "z"), c.now);
    c.run();
    CHECK(c.has("\"songName\":\"three\"") && c.has("three.jpg"));

    // A player that sends each lyric line as the title keeps its cover.
    auto line = song("line 1", "three - z");
    c.card.on_now_playing(line, c.now);
    c.run();
    CHECK(c.has("line 1") && c.has("three.jpg"));
}

void progress()
{
    Car c;
    auto n = song("one", "x");
    n.hasElapsed = true;
    n.elapsedMs = 30000;
    n.elapsedAtMs = 7;
    c.card.on_now_playing(n, c.now);
    c.run(1000);
    CHECK(c.has("\"current\":30"));
    c.run(5000);
    CHECK(c.has("\"current\":36"));
    // An update without a new position does not turn the clock back.
    c.card.on_now_playing(n, c.now);
    c.run(1000);
    CHECK(c.has("\"current\":37") && !c.has("\"current\":30"));
    n.playback = Playback::Paused;
    c.card.on_now_playing(n, c.now);
    c.run(5000);
    CHECK(c.has("\"state\":\"paused\"") && !c.has("\"current\":38"));
}

void buttons()
{
    Car c;
    CHECK(!c.says("ToggleNext")); // not our card yet
    c.card.on_now_playing(song("one", "x"), c.now);
    c.run(1000);
    CHECK(c.says("ToggleNext") == MediaKey::NextTrack && c.says("TogglePrev") == MediaKey::PreviousTrack);
    CHECK(c.says("SetPlaybackState", "XimalayaWeb", "pause") == MediaKey::Pause);
    CHECK(!c.says("SetPlaybackState", "XimalayaWeb", "play")); // already playing
    c.card.on_now_playing(song("one", "x", Playback::Paused), c.now);
    CHECK(!c.says("SetPlaybackState", "XimalayaWeb", "pause"));
    CHECK(c.says("SetPlaybackState", "XimalayaWeb", "play") == MediaKey::Play);
    CHECK(c.card.state() == State::Owns); // paused, but still shown

    // The car asks for the state: one answer, never the item, or it asks forever.
    c.run(5000);
    c.says("PlaybackStateReq", "");
    c.run(1000);
    CHECK(c.messages == 1 && c.has("PlaybackStateResp"));
    c.says("WakePlayback");
    c.run(1000);
    CHECK(c.count("NowPlayingItemDidChange") == 1);
    c.says("WakePlayback"); // the echo of our own answer
    c.run(1000);
    CHECK(c.sent.empty());
}

void yields(const char* method, const char* source, const char* state)
{
    Car c;
    c.card.on_now_playing(song("one", "x"), c.now);
    c.run(1000);
    // Another source in the car: the phone is paused and must not take the card
    // back while it still plays on.
    CHECK(c.says(method, source, state) == MediaKey::Pause && c.card.state() == State::Yielded);
    c.card.on_now_playing(song("one", "x"), c.now);
    c.card.on_now_playing(song("two", "x"), c.now);
    c.run(5000);
    CHECK(c.card.state() == State::Yielded && c.sent.empty());
    c.card.on_now_playing(song("two", "x", Playback::Paused), c.now);
    CHECK(c.card.state() == State::Idle);
    // Played on the phone again.
    c.card.on_now_playing(song("two", "x"), c.now);
    c.run(1000);
    CHECK(c.card.state() == State::Owns && c.has("MediaItemSelected") && c.has("\"songName\":\"two\""));

    // Nothing to pause: the phone may take the card whenever it plays.
    c.card.on_now_playing(song("two", "x", Playback::Paused), c.now);
    CHECK(!c.says(method, source, state) && c.card.state() == State::Idle);
}

void leaves()
{
    Car c;
    c.card.on_now_playing(song("one", "x"), c.now);
    c.run(1000);
    c.card.on_session_end();
    c.run(5000);
    CHECK(c.card.state() == State::Idle && c.messages == 1 && c.has("\"state\":\"stopped\""));

    c.card.on_now_playing(song("one", "x"), c.now);
    c.run(1000);
    CHECK(c.card.state() == State::Owns);
    c.card.set_enabled(false, c.now);
    c.run(1000);
    CHECK(c.card.state() == State::Off && c.messages == 1 && c.has("\"state\":\"stopped\""));
    c.card.on_now_playing(song("two", "x"), c.now);
    c.run(5000);
    CHECK(c.sent.empty() && !c.says("ToggleNext"));
    c.card.set_enabled(true, c.now); // shows the song that plays now
    c.run(1000);
    CHECK(c.card.state() == State::Owns && c.has("\"songName\":\"two\""));

    // The adapter restarted: everything again.
    c.card.on_car_connected();
    c.run(100);
    CHECK(c.has("\"songName\":\"two\""));
}
} // namespace

int main()
{
    shows();
    progress();
    buttons();
    yields("SleepPlayback", "XimalayaWeb", "");
    yields("SetPlaybackState", "QQMusic", "play");
    leaves();
    std::puts("Media card tests passed");
}
