#include "lyrics/lyrics_report.h"
#include "lyrics/lyrics_service.h"

#include <cassert>
#include <chrono>
#include <cstdio>

using namespace allplay;
using namespace allplay::lyrics;
using namespace std::chrono_literals;

static uint64_t now() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

static NowPlaying song(const char* line, const char* name) {
    NowPlaying n;
    n.title = line;
    n.artist = std::string(name) + " · Artist";
    n.durationMs = 60000;
    n.playback = NowPlaying::Playback::Playing;
    n.hasElapsed = true;
    n.elapsedMs = 10500;
    n.elapsedAtMs = now();
    return n;
}

int main() {
    std::mutex mu;
    Shown shown;
    shown.state = 99;
    std::atomic<int> requests{0}, near{0}, sodas{0};
    std::atomic<bool> slow{false}, broken{false}, distant{false};
    LyricsService service(
        [&](const std::string& url, std::string& body, const std::atomic<bool>& stop) {
            const bool netease = url.rfind("https://music.163.com/api/", 0) == 0;
            const bool soda = url.find("volcengine.com/") != std::string::npos || url.find("douyin.com/") != std::string::npos;
            ++(netease ? near : soda ? sodas : requests);
            assert(netease || soda || url.rfind("https://lrclib.net/api/", 0) == 0);
            while (slow && !stop) std::this_thread::sleep_for(5ms);
            if (stop) return LyricsService::Result::Stopped;
            if (broken || (distant && !netease && !soda)) return LyricsService::Result::Failed;
            if (url.find("track_id=5") != std::string::npos) {
                body = "{\"seo_track\":{},\"lyric\":{\"content\":\"[5000,900]<0,9,0>un\\n[10000,900]<0,9,0>deux\\n[50000,900]<0,9,0>trois\"}}";
                return LyricsService::Result::Ok;
            }
            if (soda) {
                body = url.find("Distinct") == std::string::npos ? "{\"errno\":0,\"data\":{\"list\":[]}}" :
                    "{\"errno\":0,\"data\":{\"list\":[{\"item_id\":\"5\",\"title\":\"Distinct\",\"duration\":60,\"author_info\":{\"name\":\"Artist\"}}]}}";
                return LyricsService::Result::Ok;
            }
            if (url.find("/lyric?") != std::string::npos) {
                body = url.find("id=7") != std::string::npos ? "{\"pureMusic\":true,\"code\":200}" :
                    "{\"lrc\":{\"lyric\":\"[00:05.00] one\\n[00:10.00] two\\n[00:50.00] three\"},\"code\":200}";
                return LyricsService::Result::Ok;
            }
            if (netease) {
                const char* name = url.find("Near") != std::string::npos ? "Near" : url.find("Quiet") != std::string::npos ? "Quiet" : "";
                body = std::string("{\"result\":{\"songs\":[{\"id\":") + (*name == 'Q' ? "7" : "8") + ",\"name\":\"" + name +
                    "\",\"artists\":[{\"name\":\"Artist\"}],\"duration\":60000}]},\"code\":200}";
                return LyricsService::Result::Ok;
            }
            body = url.find("Known") == std::string::npos ? "[]" :
                "[{\"trackName\":\"Known\",\"artistName\":\"Artist\",\"duration\":60.0,"
                "\"syncedLyrics\":\"[00:05.00] before\\n[00:10.00] during\\n[00:50.00] after\"}]";
            return LyricsService::Result::Ok;
        },
        [&](const Shown& s) { std::lock_guard<std::mutex> lock(mu); shown = s; });
    const auto wait = [&](int state, const char* before = "", const char* line = "", const char* after = "") {
        for (int i = 0; i < 400; ++i, std::this_thread::sleep_for(10ms)) {
            std::lock_guard<std::mutex> lock(mu);
            const size_t at = state == ALLPLAY_LYRICS_TIMED ? ALLPLAY_LYRICS_AROUND : ALLPLAY_LYRICS_LINES - 1; // without lyrics the current line is the last one
            if (shown.state == state && shown.lines[at - 1] == before && shown.lines[at] == line &&
                (at == ALLPLAY_LYRICS_LINES - 1 || shown.lines[at + 1] == after))
                return true;
        }
        return false;
    };
    constexpr int none = ALLPLAY_LYRICS_NONE, missing = ALLPLAY_LYRICS_MISSING, timed = ALLPLAY_LYRICS_TIMED;
    const auto full = [&] { return wait(timed, "before", "during", "after"); };
    service.start();
    assert(wait(none));
    service.update(report(song("during", "Known")));
    std::this_thread::sleep_for(200ms);
    assert(wait(none) && requests == 0 && near == 0); // switched off: nothing leaves the car
    service.configure(true, 0);
    assert(full() && requests == 1);
    service.calling(true);
    assert(wait(none));
    service.calling(false);
    assert(full());
    // Another song and a pause during a call: nothing shows, and afterwards the new song does.
    service.calling(true);
    assert(wait(none));
    auto call = song("two", "Near");
    service.update(report(call));
    call.playback = NowPlaying::Playback::Paused;
    service.update(report(call));
    std::this_thread::sleep_for(250ms);
    assert(wait(none));
    call.playback = NowPlaying::Playback::Playing;
    service.update(report(call));
    std::this_thread::sleep_for(250ms);
    assert(wait(none));
    service.calling(false);
    assert(wait(timed, "one", "two", "three") && requests == 1);
    // The phone goes away, in a call or not, and comes back with the same song.
    const int known = near;
    for (const bool active : {true, false}) {
        service.calling(active);
        service.clear();
        service.calling(false);
        assert(wait(none));
        std::this_thread::sleep_for(250ms);
        assert(wait(none));
        service.update(report(song("two", "Near")));
        assert(wait(timed, "one", "two", "three") && near == known); // not asked again
    }
    service.update(report(song("during", "Known")));
    assert(full());

    service.update(report(song("odd words", "Unknown")));
    assert(wait(missing, "", "odd words"));
    for (int i = 0; i < 100 && requests < 4; ++i) std::this_thread::sleep_for(10ms);
    assert(requests == 4); // the exact question and both searches
    service.update(report(song("during", "Known")));
    assert(full());
    service.update(report(song("odd words", "Unknown")));
    assert(wait(missing, "", "odd words"));
    std::this_thread::sleep_for(150ms);
    assert(requests == 4); // both answers were kept
    service.update(report(song("two", "Near"))); // the near source knows it: no second question
    assert(wait(timed, "one", "two", "three") && requests == 4);
    service.update(report(song("deux", "Distinct"))); // only the second source knows it
    assert(wait(timed, "un", "deux", "trois") && requests == 4);
    service.update(report(song("humming", "Quiet")));
    assert(wait(ALLPLAY_LYRICS_INSTRUMENTAL, "", "humming") && requests == 4);
    service.clear();
    assert(wait(none));

    // Starting midway through a track with the current line in title.
    auto live = song("first line", "unused");
    live.app = "网易云音乐";
    live.artist = "Near";
    live.album = "Artist";
    live.trackId = 37;
    const int initial = near;
    service.update(report(live));
    live.title = "two";
    service.update(report(live));
    assert(wait(timed, "one", "two", "three"));
    live.title = "new line";
    service.update(report(live));
    std::this_thread::sleep_for(150ms);
    assert(near == initial && requests == 4); // same cached track, no queries for the individual lines
    service.clear();
    assert(wait(none));

    distant = true; // only the second source is out of reach, the first one does not know the song
    service.update(report(song("odd words", "Seventh")));
    assert(wait(missing, "", "odd words"));
    distant = false;
    broken = true; // no network: the phone's own line
    service.update(report(song("more words", "Third")));
    assert(wait(ALLPLAY_LYRICS_OFFLINE, "", "more words"));
    broken = false;
    slow = true;
    service.update(report(song("slow words", "Fourth"))); // does not wait for the next attempt
    assert(wait(ALLPLAY_LYRICS_SEARCHING, "", "slow words"));
    std::this_thread::sleep_for(50ms);
    const int asked = near;
    service.update(report(song("next words", "Fifth"))); // drops the request for the previous song
    assert(wait(ALLPLAY_LYRICS_SEARCHING, "", "next words"));
    for (int i = 0; i < 100 && near == asked; ++i) std::this_thread::sleep_for(10ms);
    assert(near == asked + 1);
    std::this_thread::sleep_for(100ms);
    const auto begin = now();
    service.stop(); // interrupts the request
    assert(now() - begin < 1000);
    assert(wait(none));
    std::puts("lyrics service ok");
}
