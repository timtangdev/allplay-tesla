#pragma once

#include "lyrics.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <thread>

namespace allplay::lyrics {

// Looks lyrics up on music.163.com, Soda Music and lrclib.net, and hands the lines to
// show to the viewer. One thread waits for the network, the other one keeps time. Neither
// ever holds up the phone, the picture or the sound.
class LyricsService {
public:
    enum class Result { Ok, Failed, Stopped };
    // Fetches an address into the string. Gives up as soon as `stop` is set.
    using Fetch = std::function<Result(const std::string& url, std::string& body, const std::atomic<bool>& stop)>;
    // State NONE: show nothing.
    using Show = std::function<void(const Shown&)>;

    explicit LyricsService(Fetch fetch, Show show = {}) : fetch_(std::move(fetch)), show_(std::move(show)) {}
    ~LyricsService() { stop(); }

    void start();
    void stop();

    // Off also means that no song leaves the car.
    void configure(bool enabled, int delayMs);
    void calling(bool active);
    void update(const NowPlaying& now);
    void clear();

    static Result fetchHttps(const std::string& url, std::string& body, const std::atomic<bool>& stop);

private:
    void showLoop();
    void lookupLoop();
    struct Answer {
        std::vector<Line> lines;
        int why = ALLPLAY_LYRICS_MISSING; // without lines
        const char* source = "none";
        int candidates = 0;
    };
    Result lookup(const Song& song, Answer& answer);

    const Fetch fetch_;
    const Show show_;
    std::mutex mu_;
    std::condition_variable wake_;
    Engine engine_;
    bool enabled_ = false, calling_ = false;
    int delayMs_ = 0;
    std::optional<Song> job_;
    struct Known { Song song; std::vector<Line> lines; int why; };
    std::list<Known> cache_; // newest first, misses too
    std::atomic<bool> stop_{false}, drop_{false}; // drop_: also when another song is waiting
    std::thread showThread_, lookupThread_;
};

// Writes the lines to the root window for the viewer, over its own connection.
LyricsService::Show showOnRootWindow();

} // namespace allplay::lyrics
