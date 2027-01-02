#include "media_route.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

// Same line protocol as audioctl. Only fixed local commands are accepted.
// Bound I/O so a stalled audio service cannot hold up a session teardown.
bool MediaRoute::request(const char* command, std::string& reply) const {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) return false;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    struct Socket {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        ~Socket() { if (fd >= 0) close(fd); }
    } sock;
    timeval limit{0, 150000};
    const int fd = sock.fd;
    const auto size = std::strlen(command);
    if (fd < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) ||
        connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ||
        send(fd, command, size, MSG_NOSIGNAL) != ssize_t(size)) return false;

    reply.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (reply.size() < 65536 && std::chrono::steady_clock::now() < deadline) {
        char buf[4096];
        auto n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        reply.append(buf, size_t(n));
        if (reply == "ok\n" || (reply.size() >= 4 &&
            reply.compare(reply.size() - 4, 4, "\nok\n") == 0)) return true;
        if (reply.rfind("error ", 0) == 0) return false;
    }
    return false;
}

bool MediaRoute::streams(std::vector<Stream>& result) const {
    std::string reply;
    if (!request("stream-dump\n", reply) || reply.find("stream list:") == std::string::npos)
        return false;
    std::istringstream lines(reply);
    std::string line;
    Stream stream;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string key, value;
        fields >> key >> value;
        if (key == "stream:" || key.empty() || key == "ok") {
            if (!stream.name.empty() || !stream.pcm.empty()) result.push_back(std::move(stream));
            stream = {};
            if (key == "stream:") stream.name = value;
        } else if (key == "owner:") stream.owner = value;
        else if (key == "pcm:") stream.pcm = value;
        else if (key == "sink:") stream.sink = value;
        else if (key == "role:") stream.role = value;
        else if (key == "enabled:") stream.enabled = value == "1";
    }
    return true;
}

MediaRoute::State MediaRoute::status() const {
    std::vector<Stream> list;
    if (!streams(list)) return State::error;
    State result = State::absent;
    for (const auto& stream : list) {
        if (stream.name != "mediaserver" && stream.pcm != "mediaserver") continue;
        if (stream.owner.empty() || stream.pcm.empty() || stream.sink.empty()) return State::error;
        if (stream.name == "mediaserver" && stream.owner == "allplay") return State::owned;
        if (stream.enabled && stream.sink == "SINK_CABIN") result = State::shared;
        else if (stream.name == "mediaserver") return State::busy;
    }
    return result;
}

std::optional<MediaRoute::MusicRoutes> MediaRoute::nativeMusic() const {
    std::vector<Stream> list;
    if (!streams(list)) return std::nullopt;
    MusicRoutes routes;
    for (const auto& stream : list) {
        if (stream.enabled && stream.sink == "SINK_CABIN" && stream.role == "ROLE_MUSIC" &&
            !stream.owner.empty() && stream.owner != "allplay" && !stream.name.empty())
            routes.emplace(stream.name, stream.owner);
    }
    return routes;
}

bool MediaRoute::acquire() {
    std::lock_guard<std::mutex> lock(mutex);
    if (!users) {
        auto state = status();
        if (state == State::absent) {
            std::string reply;
            if (!request("stream allplay enable mediaserver cabin\n", reply)) {
                disableIfOwned();
                return false;
            }
            state = State::owned;
        }
        if (state != State::owned && state != State::shared) return false;
        owned = state == State::owned;
        std::fprintf(stderr, "audiod mediaserver cabin %s\n", owned ? "acquired" : "shared");
    }
    ++users;
    return true;
}

void MediaRoute::disableIfOwned() {
    // Native source changes can take ownership during playback. Never disable
    // that stream, or any other stream using the same underlying PCM.
    auto state = status();
    if (state == State::owned) {
        std::string reply;
        const bool ok = request("stream allplay disable mediaserver\n", reply);
        std::fprintf(stderr, "audiod mediaserver cabin %s\n", ok ? "released" : "release failed");
    } else if (state == State::error) {
        std::fputs("audiod route status unavailable\n", stderr);
    }
}

void MediaRoute::release() {
    std::lock_guard<std::mutex> lock(mutex);
    if (users && !--users && owned) {
        disableIfOwned();
        owned = false;
    }
}

void MediaRoute::recover() {
    std::lock_guard<std::mutex> lock(mutex);
    if (!users) disableIfOwned();
}

NativeMusicMonitor::~NativeMusicMonitor() {
    {
        std::lock_guard<std::mutex> lock(mutex);
        phase = Phase::Stop;
    }
    wake.notify_one();
    if (worker.joinable()) worker.join();
}

void NativeMusicMonitor::reset() {
    std::lock_guard<std::mutex> lock(mutex);
    if (phase == Phase::Off) return;
    ++turn;
    phase = Phase::Off;
    validUntil = {};
    wake.notify_one();
}

NativeMusicMonitor::Observation NativeMusicMonitor::observe(bool demand) {
    std::lock_guard<std::mutex> lock(mutex);
    if (demand && phase != Phase::Playing) {
        if (!worker.joinable()) worker = std::thread(&NativeMusicMonitor::run, this);
        ++turn;
        phase = Phase::Playing;
        newlyEnabled = false;
        validUntil = {};
        wake.notify_one();
    } else if (!demand && phase == Phase::Playing) {
        phase = Phase::Paused;
        wake.notify_one();
    }
    return {Clock::now() < validUntil, occupied, phase == Phase::Native || (phase == Phase::Playing && newlyEnabled)};
}

void NativeMusicMonitor::run() {
    // No audiod I/O on the GUI, playback or receiver pump threads.
    using namespace std::chrono_literals;
    std::unique_lock<std::mutex> lock(mutex);
    uint64_t sampled = 0;
    MediaRoute::MusicRoutes baseline;
    for (;;) {
        wake.wait(lock, [&] {
            return phase == Phase::Stop || phase == Phase::Paused ||
                   phase == Phase::Playing;
        });
        if (phase == Phase::Stop) return;
        const auto requestTurn = turn;
        const auto previous = phase;
        lock.unlock();
        auto routes = route.nativeMusic();
        lock.lock();
        if (phase == Phase::Stop) return;
        if (requestTurn != turn) continue;
        if (routes) {
            occupied = !routes->empty();
            validUntil = Clock::now() + 750ms;
            // The first snapshot may include a paused player's persistent
            // route. Only additions after that snapshot indicate a takeover.
            if (!occupied) newlyEnabled = false;
            if (sampled == turn) {
                for (const auto& entry : *routes)
                    if (!baseline.count(entry)) {
                        if (phase == Phase::Paused) phase = Phase::Native;
                        else newlyEnabled = true;
                        break;
                    }
            }
            baseline = std::move(*routes);
            sampled = turn;
        }
        wake.wait_for(lock, previous == Phase::Playing ? 200ms : 500ms, [&] {
            return turn != requestTurn || phase != previous;
        });
    }
}
