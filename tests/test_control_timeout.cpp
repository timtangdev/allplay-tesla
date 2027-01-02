// A late /feedback must not end a session while music still arrives. A phone
// that sends nothing at all is gone after the usual five seconds.
#include "airplay/rtsp.h"

#include <cassert>
#include <cstdio>
#include <future>

using namespace core::airplay;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
// An idle connection. interruptIo() and close() must both end a read.
struct Quiet final : core::ITcpStream {
    std::shared_ptr<std::atomic<int>> closed;
    std::atomic<bool> interrupted{false};
    explicit Quiet(std::shared_ptr<std::atomic<int>> c) : closed(std::move(c)) {}
    ~Quiet() override { ++*closed; }
    int read(uint8_t*, size_t, int timeout) override {
        const auto until = Clock::now() + std::chrono::milliseconds(timeout);
        while (!interrupted && Clock::now() < until) std::this_thread::sleep_for(1ms);
        return interrupted ? -1 : 0;
    }
    bool writeAll(const uint8_t*, size_t) override { return true; }
    void interruptIo() override { interrupted = true; }
    void close() override { assert(!"closed while another thread reads"); }
};

struct Listener final : core::ITcpListener {
    std::unique_ptr<core::ITcpStream> phone;
    explicit Listener(std::unique_ptr<core::ITcpStream> p) : phone(std::move(p)) {}
    bool start(const std::string&, uint16_t, std::string*) override { return true; }
    std::unique_ptr<core::ITcpStream> accept(int) override {
        if (!phone) std::this_thread::sleep_for(1ms);
        return std::move(phone);
    }
    uint16_t port() const override { return 1; }
    void stop() override {}
};

// Music stops `playing` after the connection starts. Returns how long it was kept.
double kept(Clock::duration playing, bool encrypted) {
    auto closed = std::make_shared<std::atomic<int>>(0);
    std::promise<void> gone;
    auto done = gone.get_future();
    RtspServer server;
    const auto begin = Clock::now();
    if (encrypted) server.setCipher(std::make_shared<ControlCipher>(ControlKeys{}));
    server.setMediaProbe([=] { return std::min(Clock::now(), begin + playing); });
    server.setOnDisconnect([&] { gone.set_value(); });
    server.start(std::make_unique<Listener>(std::make_unique<Quiet>(closed)),
                 [](const auto&) { return RtspResponse::ok(); });
    assert(done.wait_for(14s) == std::future_status::ready);
    const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    server.stop();
    assert(*closed == 1);
    return seconds;
}

void stopWhileReading() {
    auto closed = std::make_shared<std::atomic<int>>(0);
    RtspServer server;
    server.start(std::make_unique<Listener>(std::make_unique<Quiet>(closed)),
                 [](const auto&) { return RtspResponse::ok(); });
    std::this_thread::sleep_for(50ms);
    const auto begin = Clock::now();
    server.stop();
    assert(Clock::now() - begin < 1s && *closed == 1);
}
} // namespace

int main() {
    stopWhileReading();
    // The real timeouts, all at once.
    auto silent = std::async(std::launch::async, kept, Clock::duration(0), true);
    auto late = std::async(std::launch::async, kept, Clock::duration(2s), true);
    auto endless = std::async(std::launch::async, kept, Clock::duration(1h), true);
    auto pairing = std::async(std::launch::async, kept, Clock::duration(1h), false);
    const double times[] = {silent.get(), late.get(), endless.get(), pairing.get()};
    const double expected[] = {5, 7, 10, 5};
    for (int i = 0; i < 4; ++i) {
        std::printf("kept %.2f s, expected %.0f s\n", times[i], expected[i]);
        assert(times[i] > expected[i] - .1 && times[i] < expected[i] + 1);
    }
    std::puts("OK: control timeout follows the music");
}
