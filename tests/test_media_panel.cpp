// The media card's connection to a stand-in for the car's ChromiumAdapter, and the covers.
#include "media_panel/media_panel.h"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "media panel test failed on line %d: %s\n", __LINE__, #test); \
    std::abort(); \
} } while (false)

namespace {
using namespace allplay::media_panel;
using State = MediaCard::State;

int bound(uint16_t& port)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    socklen_t size = sizeof a;
    CHECK(fd >= 0 && !bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a));
    CHECK(!getsockname(fd, reinterpret_cast<sockaddr*>(&a), &size));
    port = ntohs(a.sin_port);
    return fd;
}

void exact(int fd, void* data, size_t size)
{
    auto* p = static_cast<uint8_t*>(data);
    while (size) {
        const ssize_t n = recv(fd, p, size, 0);
        CHECK(n > 0);
        p += n;
        size -= size_t(n);
    }
}

// One masked client frame.
std::string frame(int fd)
{
    uint8_t head[4], mask[4];
    exact(fd, head, 2);
    CHECK(head[0] == 0x81 && head[1] & 0x80);
    size_t size = head[1] & 0x7f;
    if (size == 126) {
        exact(fd, head + 2, 2);
        size = size_t(head[2]) << 8 | head[3];
    }
    exact(fd, mask, 4);
    std::string text(size, 0);
    exact(fd, text.data(), size);
    for (size_t i = 0; i < size; ++i) text[i] = char(text[i] ^ mask[i & 3]);
    return text;
}

int accepted(int listener)
{
    const int fd = accept(listener, nullptr, nullptr);
    CHECK(fd >= 0);
    const timeval limit{10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    std::string hello;
    char byte;
    while (hello.find("\r\n\r\n") == std::string::npos) { exact(fd, &byte, 1); hello += byte; }
    CHECK(hello.find("Upgrade: websocket") != std::string::npos);
    const std::string answer = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n";
    CHECK(send(fd, answer.data(), answer.size(), 0) == ssize_t(answer.size()));
    return fd;
}

std::string get(uint16_t port, const std::string& path)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    CHECK(!connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a));
    const auto request = "GET " + path + " HTTP/1.1\r\n\r\n";
    CHECK(send(fd, request.data(), request.size(), 0) > 0);
    std::string reply;
    char buf[4096];
    for (ssize_t n; (n = recv(fd, buf, sizeof buf, 0)) > 0;) reply.append(buf, size_t(n));
    close(fd);
    return reply;
}

template<class F> void wait(F test)
{
    for (int i = 0; i < 500 && !test(); ++i) usleep(10000);
    CHECK(test());
}

// Online over cellular without a plan the car stops its streaming sources by itself.
void refused()
{
    uint16_t car = 0, covers = 0;
    const int listener = bound(car);
    CHECK(!listen(listener, 1));
    close(bound(covers));
    std::atomic<int> answer{1}, asked{0}, late{0};
    MediaPanelBridge panel(covers, car, [&] {
        if (late && ++asked == 2) answer = 1; // the reason comes after the stop
        return answer.load();
    }, 20);
    allplay::NowPlaying n;
    n.title = "one";
    n.playback = allplay::NowPlaying::Playback::Playing;
    panel.update_now_playing(n);
    panel.start();
    const int fd = accepted(listener);
    usleep(300000);
    CHECK(panel.state() == State::Off); // never takes the card
    answer = 0;
    wait([&] { return panel.state() == State::Owns; });

    const std::string stop = "{\"method\":\"SetPlaybackState\",\"params\":{\"source\":\"XimalayaWeb\",\"state\":\"stop\"}}";
    const std::string press = std::string("\x81") + char(stop.size()) + stop;
    CHECK(stop.size() < 126 && send(fd, press.data(), press.size(), 0) == ssize_t(press.size()));
    std::optional<core::MediaKey> key;
    wait([&] { return key || (key = panel.take_key()); });
    CHECK(key == core::MediaKey::Pause); // the user
    answer = -1; // unknown changes nothing
    usleep(200000);
    CHECK(panel.state() == State::Owns);
    answer = 1;
    CHECK(send(fd, press.data(), press.size(), 0) == ssize_t(press.size()));
    wait([&] { return panel.state() == State::Off; });
    usleep(100000);
    CHECK(!panel.take_key()); // the car itself: the phone plays on
    answer = 0;
    wait([&] { return panel.state() == State::Owns; });
    late = 1;
    CHECK(send(fd, press.data(), press.size(), 0) == ssize_t(press.size()));
    wait([&] { return panel.state() == State::Off; });
    usleep(400000);
    CHECK(!panel.take_key());
    late = 0;
    panel.set_enabled(false);
    answer = 0;
    usleep(300000);
    CHECK(panel.state() == State::Off); // switched off stays off
    panel.set_enabled(true);
    wait([&] { return panel.state() == State::Owns; });
    close(fd);
    close(listener);
}
} // namespace

int main()
{
    refused();
    uint16_t car = 0, covers = 0;
    const int listener = bound(car);
    CHECK(!listen(listener, 1));
    close(bound(covers)); // a free port
    MediaPanelBridge panel(covers, car);
    allplay::NowPlaying n;
    n.title = "歌名";
    n.playback = allplay::NowPlaying::Playback::Playing;
    panel.update_now_playing(n);
    CHECK(panel.state() == State::Off); // the car is not there yet
    panel.start();
    const int fd = accepted(listener);
    wait([&] { return panel.state() == State::Owns; });

    const Bytes jpeg{0xff, 0xd8, 'c', 'o', 'v', 'e', 'r'};
    panel.update_artwork(jpeg);
    CHECK(frame(fd).find("MediaItemSelected") != std::string::npos);
    std::string item;
    while (item.find("NowPlayingItemDidChange") == std::string::npos) item = frame(fd);
    CHECK(item.find("\"songName\":\"歌名\"") != std::string::npos);
    const std::string base = "http://127.0.0.1:" + std::to_string(covers);
    const auto from = item.find(base);
    CHECK(from != std::string::npos);
    const auto url = item.substr(from + base.size(), item.find('"', from) - from - base.size());
    const auto reply = get(covers, url);
    CHECK(reply.compare(0, 12, "HTTP/1.1 200") == 0 && reply.substr(reply.size() - 7) == "\xff\xd8" "cover");
    CHECK(get(covers, "/cover/other.jpg").compare(0, 12, "HTTP/1.1 404") == 0);
    CHECK(get(covers, "/etc/passwd").compare(0, 12, "HTTP/1.1 404") == 0);

    // Two messages in one piece: next track, then another source.
    std::string out;
    for (const std::string text : {"{\"method\":\"ToggleNext\"}",
                                   "{\"method\":\"SleepPlayback\",\"params\":{\"source\":\"XimalayaWeb\"}}"})
        out += std::string("\x81") + char(text.size()) + text;
    CHECK(send(fd, out.data(), out.size(), 0) == ssize_t(out.size()));
    wait([&] { return panel.state() == State::Yielded; });
    CHECK(panel.take_key() == core::MediaKey::NextTrack && panel.take_key() == core::MediaKey::Pause);
    CHECK(!panel.take_key());

    // The adapter goes away and comes back.
    close(fd);
    wait([&] { return panel.state() == State::Off; });
    const int again = accepted(listener);
    wait([&] { return panel.state() == State::Yielded; });
    close(again);
    close(listener);
    const auto start = std::chrono::steady_clock::now();
    panel.stop();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    std::puts("Media panel tests passed");
}
