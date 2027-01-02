#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

// A single receiver may play music and Siri at the same time. Keep one cabin
// route until the last PCM closes. A route provided by another app is borrowed.
class MediaRoute {
public:
    static constexpr const char* cabinSocket = "/var/run/audiod/audiod.sock";
    explicit MediaRoute(const char* socketPath = cabinSocket) : path(socketPath) {}
    bool acquire();
    void release();
    void recover();
    using MusicRoutes = std::set<std::pair<std::string, std::string>>;
    std::optional<MusicRoutes> nativeMusic() const;
private:
    struct Stream {
        std::string name, owner, sink, pcm, role;
        bool enabled = false;
    };
    enum class State { error, absent, owned, shared, busy };
    const std::string path;
    std::mutex mutex;
    unsigned users = 0;
    bool owned = false;

    bool request(const char* command, std::string& reply) const;
    bool streams(std::vector<Stream>& result) const;
    State status() const;
    void disableIfOwned();
};

// An enabled route can be idle. It is a fallback when QtCar cannot report
// playback, never sufficient evidence for a play/pause toggle.
class NativeMusicMonitor {
public:
    struct Observation {
        bool known = false, occupied = false, selected = false;
    };
private:
    using Clock = std::chrono::steady_clock;
    MediaRoute route;
    std::mutex mutex;
    std::condition_variable wake;
    enum class Phase { Off, Playing, Paused, Native, Stop };
    Phase phase = Phase::Off;
    uint64_t turn = 0;
    Clock::time_point validUntil{};
    bool occupied = false, newlyEnabled = false;
    std::thread worker;
    void run();
public:
    explicit NativeMusicMonitor(const char* socketPath = MediaRoute::cabinSocket) : route(socketPath) {}
    ~NativeMusicMonitor();
    Observation observe(bool demand);
    void reset();
};
