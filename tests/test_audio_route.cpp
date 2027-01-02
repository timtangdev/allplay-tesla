// Offline test of the media route protocol. No audio device or system daemon.
#include "media_route.h"
#include "audio_output.h"
#include "music_focus.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "media route test failed at line %d: %s\n", __LINE__, #test); \
    std::exit(1); } } while (0)

void musicFocus() {
    using namespace allplay;
    using namespace std::chrono_literals;
    using Source = MediaSource;
    using Native = NativePlayback;
    using Gate = MusicGate;
    const auto t = std::chrono::steady_clock::now();
    const NativeMusicMonitor::Observation shared{true, true, false}, free{true, false, false};
    AudioActivity audio;
    MusicFocus focus;
    CHECK(focus.update(audio, {}, false, true, t) == Source::Idle && audio.gate == Gate::Waiting);
    CHECK(focus.update(audio, shared, true, true, t) == Source::Starting);
    focus.sample(Native::Stopped, false); // Stale, from before the request.
    CHECK(focus.update(audio, shared, true, true, t + 10ms) == Source::Starting);
    focus.sample(Native::Playing, true);
    CHECK(focus.update(audio, shared, true, true, t + 50ms) == Source::Starting);
    CHECK(audio.gate == Gate::Waiting && !focus.takePause());
    focus.sample(Native::Stopped, true); // QtCar paused, route still enabled.
    CHECK(focus.update(audio, shared, true, true, t + 200ms) == Source::Idle && audio.gate == Gate::Open);
    audio.media.written(t + 210ms);
    CHECK(focus.update(audio, shared, true, true, t + 220ms) == Source::CarPlay);
    focus.sample(Native::Playing, false); // Same route, playback restarted.
    CHECK(focus.update(audio, shared, true, true, t + 230ms) == Source::QtCar);
    CHECK(audio.gate == Gate::Blocked && !audio.media.active(t + 240ms) && focus.takePause());
    focus.sample(Native::Stopped, false);
    CHECK(focus.update(audio, free, true, true, t + 2s) == Source::QtCar);
    CHECK(audio.gate == Gate::Blocked && !focus.takePause()); // No ping-pong.
    CHECK(focus.update(audio, free, false, true, t + 3s) == Source::Idle);
    CHECK(focus.update(audio, free, true, true, t + 4s) == Source::Starting);
    focus.sample(Native::Playing, true); // Pause was ignored.
    focus.sample(Native::Unknown, true); // A missing getter cannot confirm a pause.
    CHECK(focus.update(audio, free, true, true, t + 4600ms) == Source::QtCar);
    CHECK(audio.gate == Gate::Blocked && focus.takePause());

    // No optional Qt getter. A persistent route alone must not cancel phone playback.
    focus.update(audio, free, false, true, t + 5s);
    focus.update(audio, free, true, true, t + 6s);
    focus.sample(Native::Unknown, true);
    focus.update(audio, {}, true, true, t + 6100ms);
    CHECK(audio.gate == Gate::Open && !focus.takePause()); // Unknown must not mute CarPlay.
    focus.update(audio, free, true, true, t + 6200ms);
    CHECK(audio.gate == Gate::Open);
    focus.update(audio, {}, true, false, t + 7s);
    CHECK(audio.gate == Gate::Open && !focus.takePause());
    CHECK(focus.update(audio, {true,true,true}, true, false, t + 8s) == Source::QtCar && focus.takePause());
    focus.update(audio, shared, false, false, t + 9s);
    CHECK(focus.update(audio, shared, true, false, t + 10s) == Source::Idle && !focus.takePause());
    CHECK(audio.gate == Gate::Open);
    focus.update(audio, shared, false, true, t + 11s);
    CHECK(focus.update(audio, shared, true, true, t + 12s) == Source::Starting);
    focus.sample(Native::Playing, true);
    focus.detachControls();
    CHECK(focus.update(audio, free, true, true, t + 12100ms) == Source::QtCar);
    CHECK(!focus.takePause() && audio.gate == Gate::Blocked);
    focus.update(audio, free, false, true, t + 13s);
    focus.update(audio, free, true, true, t + 14s);
    focus.sample(Native::Unknown, true);
    CHECK(focus.update(audio, shared, true, true, t + 14100ms) == Source::Idle);
    CHECK(audio.gate == Gate::Open && !focus.takePause());
    audio.media.written(t + 14200ms);
    CHECK(focus.update(audio, shared, true, true, t + 14300ms) == Source::CarPlay);
    CHECK(focus.update(audio, {true,true,true}, true, true, t + 14400ms) == Source::QtCar);
    focus.detachControls();
    CHECK(!focus.takePause());
}

// With the media card the car itself switches between its player and the phone.
void cardFocus() {
    using namespace allplay;
    using namespace std::chrono_literals;
    using Source = MediaSource;
    using Native = NativePlayback;
    using Gate = MusicGate;
    const auto t = std::chrono::steady_clock::now();
    const NativeMusicMonitor::Observation shared{true, true, false};
    AudioActivity audio;
    MusicFocus focus;
    auto at = [&](std::chrono::milliseconds ms, bool demand, CardUse card) {
        return focus.update(audio, shared, demand, true, t + ms, card);
    };
    // Audio first, then the phone's "playing": no pause request in between.
    CHECK(at(0ms, true, CardUse::Free) == Source::Idle && audio.gate == Gate::Waiting);
    CHECK(at(300ms, true, CardUse::Free) == Source::Idle);
    CHECK(at(350ms, true, CardUse::Phone) == Source::CarPlay && audio.gate == Gate::Open);
    // Our own card makes the car report playback.
    focus.sample(Native::Playing, false);
    CHECK(at(400ms, true, CardUse::Phone) == Source::CarPlay && audio.gate == Gate::Open && !focus.takePause());
    CHECK(at(9s, false, CardUse::Phone) == Source::CarPlay); // paused: play on the wheel resumes the phone
    // Another source in the car. The card pauses the phone, not this class.
    CHECK(at(10s, true, CardUse::Car) == Source::QtCar && audio.gate == Gate::Blocked && !focus.takePause());
    focus.sample(Native::Playing, false);
    CHECK(at(11s, true, CardUse::Free) == Source::QtCar && audio.gate == Gate::Blocked && !focus.takePause());
    CHECK(at(12s, false, CardUse::Free) == Source::QtCar);
    CHECK(at(13s, true, CardUse::Phone) == Source::CarPlay && audio.gate == Gate::Open);
    // Switched off in the settings: the last report was about our card.
    focus.sample(Native::Playing, false);
    CHECK(at(14s, true, CardUse::Absent) == Source::Starting && !focus.takePause());
    focus.sample(Native::Stopped, true);
    CHECK(at(14100ms, true, CardUse::Absent) == Source::Idle && audio.gate == Gate::Open);
    CHECK(at(15s, false, CardUse::Absent) == Source::Idle);
    // A phone that never reports its playback still gets its turn.
    CHECK(at(20s, true, CardUse::Free) == Source::Idle && audio.gate == Gate::Waiting);
    CHECK(at(20700ms, true, CardUse::Free) == Source::Starting);
    focus.sample(Native::Stopped, true);
    CHECK(at(20800ms, true, CardUse::Free) == Source::Idle && audio.gate == Gate::Open);
}

void playbackActivity(const char *dir) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using Role = core::IAudioOutput::Role;
    AudioActivity audioState;
    auto &activity = audioState.prompt;
    auto &music = audioState.media;
    const auto start = Clock::now();
    CHECK(!activity.active(start));
    activity.written(start);
    CHECK(activity.active(start + 399ms) && !activity.active(start + 400ms));
    activity.written(start + 300ms);
    CHECK(activity.active(start + 600ms));
    activity.clear();
    music.written(start);
    CHECK(music.active(start + 799ms) && !music.active(start + 800ms));
    music.clear();

    // Isolated null PCMs only. Silent samples on the test page still count.
    const std::string path = std::string(dir) + "/asound.conf";
    auto *config = std::fopen(path.c_str(), "w");
    CHECK(config);
    std::fputs("pcm.music { type null }\npcm.guidance { type null }\n", config);
    CHECK(std::fclose(config) == 0 && setenv("ALSA_CONFIG_PATH", path.c_str(), 1) == 0);
    auto audio = makeAudioOutput("music", "guidance", false, &audioState);
    auto main = audio->makeStream(Role::Main);
    auto prompt = audio->makeStream(Role::Alternate);
    auto media = audio->makeStream(Role::Media);
    auto write = [](core::IAudioOutput &stream, uint8_t sample = 0) {
        const uint8_t data[960 * 2]{sample};
        stream.configure(core::AudioCodec::LPCM, 48000, 1);
        for (int i = 0; i < 4; ++i) stream.feed(data, sizeof data, i * 960);
    };
    write(*main, 1);
    write(*media); // An open but silent media stream does not own track buttons.
    std::this_thread::sleep_for(100ms);
    CHECK(!activity.active() && !music.active() && !audioState.demand.active());
    audioState.gate = MusicGate::Blocked;
    write(*media, 1);
    write(*prompt);
    auto deadline = Clock::now() + 2s;
    while (!activity.active() && Clock::now() < deadline) std::this_thread::sleep_for(2ms);
    CHECK(activity.active() && !music.active() && audioState.demand.active());
    main->reset();
    prompt->reset();
    CHECK(activity.active()); // gap while a new 101 stream is set up
    auto fallback = makeAudioOutput("music", "missing", false, &audioState)->makeStream(Role::Alternate);
    write(*fallback, 1);
    deadline = Clock::now() + 200ms;
    while (activity.active() && Clock::now() < deadline) std::this_thread::sleep_for(2ms);
    fallback->reset();
    CHECK(!activity.active() && !music.active());
    audioState.gate = MusicGate::Waiting;
    write(*media, 1);
    std::this_thread::sleep_for(120ms);
    CHECK(!music.active() && audioState.demand.active());
    audioState.gate = MusicGate::Open;
    deadline = Clock::now() + 2s;
    while (!music.active() && Clock::now() < deadline) std::this_thread::sleep_for(2ms);
    CHECK(music.active() && !activity.active());
    deadline = Clock::now() + 2s;
    while (music.active() && Clock::now() < deadline) std::this_thread::sleep_for(2ms);
    CHECK(!music.active()); // No teardown needed on pause.
    audioState.gate = MusicGate::Waiting;
    write(*media, 1);
    CHECK(media->queuedMediaMs() > 0);
    audioState.demand.clear(); // Disconnected while still waiting.
    deadline = Clock::now() + 1s;
    while (media->queuedMediaMs() && Clock::now() < deadline) std::this_thread::sleep_for(2ms);
    CHECK(!media->queuedMediaMs() && !music.active());
    media->reset();
    CHECK(unlink(path.c_str()) == 0);
    std::puts("OK: independent media and navigation focus, silence, expiry and fallback");
}

struct Daemon {
    std::atomic<const char*> owner{nullptr};
    std::atomic<const char*> role{"ROLE_MUSIC"};
    std::atomic<bool> truncate{false};
    std::atomic<int> dumps{0}, enables{0}, disables{0};

    std::string reply(const std::string& line) {
        if (line == "stream-dump\n") {
            std::string text = "\nstream list:\n\n";
            const char* who = owner.load();
            const std::string name = who ? "mediaserver" : "chromium-app";
            text += "stream: " + name + "\n\towner: " + (who ? who : "chromium") +
                    "\n\trole: " + role.load() + "\n\tenabled: 1\n\tpersist: 1\n\tpcm: " + name +
                    "\n\tsink: SINK_CABIN\n\tvolume: 1.000000\n\tsink_dev: SINK_DEV_MEDIA0\n\n";
            if (!truncate) text += "ok\n";
            ++dumps;
            return text;
        }
        if (line == "stream allplay enable mediaserver cabin\n") {
            CHECK(!owner.load() && !truncate);
            owner = "allplay";
            ++enables;
        } else {
            CHECK(line == "stream allplay disable mediaserver\n");
            CHECK(owner.load() && !std::strcmp(owner.load(), "allplay") && !truncate);
            owner = nullptr;
            ++disables;
        }
        return "ok\n";
    }

    void serve(int listener) {
        for (;;) {
            int fd = accept(listener, nullptr, nullptr);
            if (fd < 0) return;  // listener shutdown
            std::string line;
            char ch;
            while (recv(fd, &ch, 1, 0) == 1) {
                line += ch;
                CHECK(line.size() < 128);
                if (ch != '\n') continue;
                auto text = reply(line);
                CHECK(send(fd, text.data(), text.size(), MSG_NOSIGNAL) == ssize_t(text.size()));
                line.clear();
                if (truncate) break;  // EOF before the final acknowledgement
            }
            CHECK(line.empty());
            close(fd);
        }
    }
};

void checkNativeSelection(const char* path, Daemon& daemon) {
    using namespace std::chrono_literals;
    auto wait = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!ready()) {
            CHECK(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(5ms);
        }
    };
    const int initial = daemon.dumps;
    const int enables = daemon.enables, disables = daemon.disables;
    NativeMusicMonitor monitor(path);
    CHECK(!monitor.observe(false).selected && daemon.dumps == initial);
    daemon.owner = "usb"; // A borrowed route is not a fresh source selection.
    CHECK(!monitor.observe(true).selected);
    wait([&] { return daemon.dumps >= initial + 1; });
    CHECK(!monitor.observe(false).selected);
    wait([&] { return daemon.dumps >= initial + 2; });
    CHECK(!monitor.observe(false).selected);
    daemon.role = "ROLE_ANNOUNCEMENT";
    daemon.owner = "navigation";
    wait([&] { return daemon.dumps >= initial + 3; });
    CHECK(!monitor.observe(false).selected);
    daemon.owner = "allplay";
    daemon.role = "ROLE_MUSIC";
    wait([&] { return daemon.dumps >= initial + 4; });
    CHECK(!monitor.observe(false).selected);
    daemon.owner = "master-source-controller";
    wait([&] { return monitor.observe(false).selected; });
    CHECK(monitor.observe(false).selected);
    CHECK(!monitor.observe(true).selected);
    wait([&] { const auto s = monitor.observe(true); return s.known && s.occupied && !s.selected; });
    daemon.owner = "allplay";
    wait([&] { const auto s = monitor.observe(true); return s.known && !s.occupied; });
    daemon.owner = "usb";
    wait([&] { const auto s = monitor.observe(true); return s.known && s.occupied && s.selected; });
    daemon.truncate = true;
    wait([&] { return !monitor.observe(true).known; });
    daemon.truncate = false;
    wait([&] { return monitor.observe(true).known; });
    monitor.reset();
    CHECK(!monitor.observe(false).selected);
    CHECK(daemon.enables == enables && daemon.disables == disables);
}
} // namespace

int main() {
    musicFocus();
    cardFocus();
    char dir[] = "/tmp/allplay-route-XXXXXX";
    CHECK(mkdtemp(dir));
    playbackActivity(dir);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s/audiod.sock", dir);
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(listener >= 0 && bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0);
    CHECK(listen(listener, 4) == 0);
    Daemon daemon;
    std::thread server([&] { daemon.serve(listener); });
    {
        MediaRoute route(addr.sun_path);
        CHECK(route.acquire() && route.acquire());
        route.release();
        CHECK(daemon.dumps == 1 && daemon.enables == 1 && daemon.disables == 0);
        route.release();
        CHECK(daemon.dumps == 2 && daemon.disables == 1);

        daemon.owner = "usb";
        route.recover();
        CHECK(route.acquire());
        route.release();
        CHECK(daemon.enables == 1 && daemon.disables == 1);

        daemon.owner = nullptr;
        CHECK(route.acquire());
        daemon.owner = "master-source-controller";
        route.release();
        CHECK(daemon.enables == 2 && daemon.disables == 1);

        daemon.owner = nullptr;
        daemon.truncate = true;
        CHECK(!route.acquire());
        daemon.owner = "allplay";
        route.recover();
        CHECK(daemon.enables == 2 && daemon.disables == 1);
        daemon.truncate = false;
        route.recover();
        CHECK(daemon.disables == 2 && !daemon.owner.load());
    }
    checkNativeSelection(addr.sun_path, daemon);
    shutdown(listener, SHUT_RDWR);
    server.join();
    close(listener);
    CHECK(unlink(addr.sun_path) == 0 && rmdir(dir) == 0);
    std::puts("OK: shared audio route, owner changes, truncated dump and recovery");
}
