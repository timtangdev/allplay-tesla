// A music stream on memory sockets: lost packets are asked for again, each
// answer is used once, and a stream without a control port steps over the gap.
#include "airplay/audio_stream.h"
#include "crypto/chacha20poly1305.h"
#include "crypto/hkdf.h"

#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>

using Bytes = std::vector<uint8_t>;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
constexpr uint16_t phonePort = 6001;

struct Phone : core::IAudioOutput {
    std::mutex mutex;
    std::condition_variable played;
    std::deque<Bytes> data, control;
    std::vector<std::pair<unsigned, unsigned>> asked;
    std::vector<unsigned> order;
    Clock::time_point last{};
    int ignore = 0;          // requests left without an answer
    bool viaData = false;    // answer on the data port
    Bytes secret = Bytes(32, 9), key;

    Phone() : key(core::crypto::hkdfSha512(secret, "DataStream-Salt7", "DataStream-Output-Encryption-Key", 32)) {}

    Bytes packet(unsigned seq) {
        Bytes p{0x80, 0x60, uint8_t(seq >> 8), uint8_t(seq), 0, 0, uint8_t(seq >> 8), uint8_t(seq), 0, 0, 0, 1};
        const Bytes sound(12, uint8_t(seq));
        const auto nonce = core::crypto::nonce64(seq + 1);
        const auto sealed = core::crypto::chachaSeal(key.data(), nonce, p.data() + 4, 8, sound.data(), sound.size());
        p.insert(p.end(), sealed.begin(), sealed.end());
        p.insert(p.end(), nonce.begin() + 4, nonce.end());
        return p;
    }
    void send(unsigned seq) {
        std::lock_guard<std::mutex> lock(mutex);
        data.push_back(packet(seq & 0xffff));
    }
    void request(const uint8_t* p, size_t n) {
        std::lock_guard<std::mutex> lock(mutex);
        assert(n == 8 && p[0] == 0x80 && p[1] == 0xd5 && p[2] == 0 && p[3] == 1);
        const unsigned first = (p[4] << 8) | p[5], count = (p[6] << 8) | p[7];
        asked.emplace_back(first, count);
        if (ignore && ignore--) return;
        for (unsigned i = 0; i < count; ++i) {
            Bytes answer{0x80, 0xd6, 0, 1};
            const auto original = packet((first + i) & 0xffff);
            answer.insert(answer.end(), original.begin(), original.end());
            auto& queue = viaData ? data : control;
            queue.push_back(answer);
            queue.push_back(answer);   // a duplicate must not be played
        }
    }
    void waitPlayed(size_t n) {
        std::unique_lock<std::mutex> lock(mutex);
        assert(played.wait_for(lock, 2s, [&] { return order.size() >= n; }));
    }
    void configure(core::AudioCodec, int, int) override {}
    void feed(const uint8_t* p, size_t n, uint32_t stamp) override {
        std::lock_guard<std::mutex> lock(mutex);
        assert(n == 12 && p[0] == uint8_t(stamp));
        order.push_back(stamp);
        last = Clock::now();
        played.notify_all();
    }
    void reset() override {}
};

struct Socket final : core::IUdpSocket {
    Phone& phone;
    const bool control;
    Socket(Phone& p, bool c) : phone(p), control(c) {}
    bool bind(uint16_t, std::string*) override { return true; }
    uint16_t port() const override { return control ? 5001 : 5000; }
    void close() override {}
    bool send(const uint8_t*, size_t) override { return false; }
    bool sendTo(const core::UdpPeer& peer, uint16_t port, const uint8_t* p, size_t n) override {
        assert(control && peer.valid && port == phonePort);
        phone.request(p, n);
        return true;
    }
    int recv(uint8_t* out, size_t size, int timeout) override {
        const auto until = Clock::now() + std::chrono::milliseconds(timeout);
        do {
            {
                std::lock_guard<std::mutex> lock(phone.mutex);
                auto& queue = control ? phone.control : phone.data;
                if (!queue.empty()) {
                    const auto p = std::move(queue.front());
                    queue.pop_front();
                    assert(p.size() <= size);
                    std::memcpy(out, p.data(), p.size());
                    return int(p.size());
                }
            }
            if (timeout) std::this_thread::sleep_for(1ms);
        } while (Clock::now() < until);
        return 0;
    }
};

std::unique_ptr<core::airplay::AudioStream> start(Phone& phone, bool resend) {
    core::UdpPeer peer;
    peer.valid = true;
    bool control = false;
    return std::make_unique<core::airplay::AudioStream>(core::IAudioOutput::Role::Main,
        [&]() -> std::unique_ptr<core::IUdpSocket> {
            auto socket = std::make_unique<Socket>(phone, control);
            control = true;
            return socket;
        }, phone.secret, "7", core::AudioCodec::AAC_LC, 48000, 2, &phone,
        peer, resend ? phonePort : uint16_t(0));
}

void recovered(bool viaData, int ignore, unsigned first) {
    Phone phone;
    phone.viaData = viaData;
    phone.ignore = ignore;
    auto stream = start(phone, true);
    assert(stream->lastPacket() == Clock::time_point{});
    // Packets 2, 3 and 6 are lost. The sequence number may wrap in between.
    for (unsigned i : {0, 1, 4, 5, 7}) phone.send(first + i);
    phone.waitPlayed(8);
    std::this_thread::sleep_for(20ms);
    assert(Clock::now() - stream->lastPacket() < 1s);
    stream->stop();
    assert(phone.order.size() == 8);
    for (unsigned i = 0; i < 8; ++i) assert(phone.order[i] == ((first + i) & 0xffff));
    assert(phone.asked[0] == std::make_pair((first + 2) & 0xffff, 2u));
    assert(phone.asked.size() == size_t(ignore ? 2 + ignore : 2));
}

void gaveUp() {
    Phone phone;
    phone.ignore = 100;
    auto stream = start(phone, true);
    const auto begin = Clock::now();
    for (unsigned i : {10, 12, 13}) phone.send(i);
    phone.waitPlayed(3);
    stream->stop();
    assert((phone.order == std::vector<unsigned>{10, 12, 13}));
    assert(phone.asked.size() == 2);   // asked twice, then the music goes on
    assert(phone.last - begin >= 135ms && phone.last - begin < 500ms);
}

void noControlPort() {
    Phone phone;
    auto stream = start(phone, false);
    const auto begin = Clock::now();
    for (unsigned i : {10, 12, 11, 14}) phone.send(i);   // 11 is only late, 13 is lost
    phone.waitPlayed(4);
    stream->stop();
    assert((phone.order == std::vector<unsigned>{10, 11, 12, 14}));
    assert(phone.asked.empty());
    assert(phone.last - begin >= 40ms && phone.last - begin < 400ms);
}

void outage() {
    Phone phone;
    auto stream = start(phone, true);
    for (unsigned i : {10, 500, 501}) phone.send(i);   // too much to ask for
    phone.waitPlayed(3);
    stream->stop();
    assert((phone.order == std::vector<unsigned>{10, 500, 501}) && phone.asked.empty());
}
} // namespace

int main() {
    recovered(false, 0, 100);
    recovered(true, 0, 100);
    recovered(false, 0, 65533);
    recovered(false, 1, 100);
    gaveUp();
    noControlPort();
    outage();
    std::puts("OK: lost music packets are asked for again, played once and in order");
}
