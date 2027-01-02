#include "media_panel.h"
#include "cover_placeholder.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <openssl/rand.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <utility>

namespace allplay::media_panel {

namespace {
constexpr int kIdlePollMs = 1000;
constexpr int kStopMs = 200;
constexpr int kAllowedInARow = 3; // Wi-Fi at the edge of its range comes and goes

bool send_all(int fd, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    while (len > 0) {
        const ssize_t n = ::send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

bool send_all(int fd, const std::string& text) { return send_all(fd, text.data(), text.size()); }

void set_timeouts(int fd, int seconds) {
    const struct timeval tv { seconds, 0 };
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

sockaddr_in loopback(uint16_t port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    return addr;
}

std::string random_hex() {
    uint8_t r[4];
    RAND_bytes(r, sizeof(r));
    char hex[9];
    std::snprintf(hex, sizeof(hex), "%02x%02x%02x%02x", r[0], r[1], r[2], r[3]);
    return hex;
}

// RFC 6455 masked client frame
bool ws_send(int fd, uint8_t opcode, const uint8_t* data, size_t len) {
    uint8_t mask[4];
    RAND_bytes(mask, 4);
    Bytes frame;
    frame.reserve(len + 14);
    frame.push_back(0x80 | opcode);
    if (len < 126) {
        frame.push_back(static_cast<uint8_t>(0x80 | len));
    } else if (len <= 0xffff) {
        frame.push_back(0x80 | 126);
        append_u16_be(frame, static_cast<uint16_t>(len));
    } else {
        frame.push_back(0x80 | 127);
        append_u64_be(frame, len);
    }
    append_bytes(frame, mask, 4);
    for (size_t i = 0; i < len; ++i) frame.push_back(data[i] ^ mask[i & 3]);
    return send_all(fd, frame.data(), frame.size());
}
} // namespace

int streaming_refused() {
    FILE* f = ::popen("timeout 1 /usr/local/bin/lv GUI_assistantBlockedReason 2>/dev/null", "re");
    if (!f) return -1;
    char line[96] = "";
    const bool read = std::fgets(line, sizeof(line), f) != nullptr;
    if (::pclose(f) != 0 || !read) return -1;
    return std::strstr(line, "OnCellWithNoPremiumConnectivity") ? 1 : 0;
}

MediaPanelBridge::MediaPanelBridge(uint16_t cover_http_port, uint16_t adapter_ws_port,
                                   std::function<int()> refused, int refused_poll_ms)
    : http_port_(cover_http_port), ws_port_(adapter_ws_port),
      covers_(Bytes(kCoverPlaceholderJpg, kCoverPlaceholderJpg + sizeof(kCoverPlaceholderJpg))),
      refused_(std::move(refused)), refused_poll_ms_(refused_poll_ms),
      card_("carplay-" + random_hex(), "http://127.0.0.1:" + std::to_string(cover_http_port) + "/cover/",
            covers_.placeholder()),
      wake_fd_(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {
    // Nothing is shown before the first answer.
    if (refused_) card_.set_refused(true, now_ms());
}

// Without the lock: the thread that talks to the phone must not wait for the answer.
void MediaPanelBridge::check_refused(bool at_once) {
    const uint64_t now = now_ms();
    if (!refused_ || (!at_once && now < next_refused_)) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!card_.has_song()) return;
    }
    const int answer = refused_();
    next_refused_ = now_ms() + uint64_t(refused_poll_ms_);
    allowed_in_a_row_ = answer == 0 ? allowed_in_a_row_ + 1 : 0;
    if (answer != 1 && refused_known_ && allowed_in_a_row_ < kAllowedInARow) return;
    refused_known_ = true;
    std::lock_guard<std::mutex> lk(mu_);
    card_.set_refused(answer == 1, now_ms());
}

MediaPanelBridge::~MediaPanelBridge() {
    stop();
    if (wake_fd_ >= 0) ::close(wake_fd_);
}

MediaCard::State MediaPanelBridge::state() {
    std::lock_guard<std::mutex> lk(mu_);
    return connected_ ? card_.state() : MediaCard::State::Off;
}

std::optional<core::MediaKey> MediaPanelBridge::take_key() {
    std::lock_guard<std::mutex> lk(mu_);
    if (keys_.empty()) return std::nullopt;
    const auto key = keys_.front();
    keys_.pop_front();
    return key;
}

void MediaPanelBridge::start() {
    if (http_thread_.joinable()) return;
    stop_.store(false);
    http_thread_ = std::thread(&MediaPanelBridge::http_loop, this);
    ws_thread_ = std::thread(&MediaPanelBridge::ws_loop, this);
}

void MediaPanelBridge::stop() {
    stop_.store(true);
    wake();
    if (http_thread_.joinable()) http_thread_.join();
    if (ws_thread_.joinable()) ws_thread_.join();
}

void MediaPanelBridge::wake() {
    const uint64_t one = 1;
    const ssize_t r = ::write(wake_fd_, &one, sizeof(one));
    (void)r;
}

void MediaPanelBridge::press(core::MediaKey key) {
    if (keys_.size() < 8) keys_.push_back(key);
}

void MediaPanelBridge::pause_for(int ms) {
    for (; ms > 0 && !stop_.load(); ms -= 100) ::usleep(100000);
}

void MediaPanelBridge::set_enabled(bool enable) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        card_.set_enabled(enable, now_ms());
    }
    wake();
}

void MediaPanelBridge::update_now_playing(const ::allplay::NowPlaying& info) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        card_.on_now_playing(info, now_ms());
    }
    wake();
}

void MediaPanelBridge::update_artwork(const Bytes& jpeg) {
    const std::string cover = covers_.put(jpeg);
    {
        std::lock_guard<std::mutex> lk(mu_);
        card_.on_cover(cover, now_ms());
    }
    wake();
}

void MediaPanelBridge::clear() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        card_.on_session_end();
        keys_.clear();
    }
    wake();
}

// --- Covers -----------------------------------------------------------------------------------

void MediaPanelBridge::http_loop() {
    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listener < 0) return;
    const int one = 1;
    ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    const sockaddr_in addr = loopback(http_port_);
    if (::bind(listener, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listener, 4) != 0) {
        std::fprintf(stderr, "[MediaCard] covers=off port=%u error=%s\n", unsigned(http_port_), std::strerror(errno));
        ::close(listener);
        return;
    }
    while (!stop_.load()) {
        struct pollfd p { listener, POLLIN, 0 };
        if (::poll(&p, 1, 250) <= 0) continue;
        const int fd = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) continue;
        set_timeouts(fd, 1);
        serve_cover(fd);
        ::close(fd);
    }
    ::close(listener);
}

void MediaPanelBridge::serve_cover(int fd) {
    char buf[1024];
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) return;
    const std::string request(buf, std::min(static_cast<size_t>(n), std::string(buf, n).find("\r\n")));
    static const std::string kPath = " /cover/";
    std::shared_ptr<const Bytes> image;
    const size_t at = request.find(kPath);
    if (at != std::string::npos) {
        const size_t from = at + kPath.size();
        image = covers_.get(request.substr(from, request.find_first_of(" ?", from) - from));
    }
    std::fprintf(stderr, "[MediaCard] cover_request status=%d\n", image ? 200 : 404);
    if (!image) {
        send_all(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    const bool ok = send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                                     std::to_string(image->size()) +
                                     "\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    if (ok && request.compare(0, 5, "HEAD ") != 0) send_all(fd, image->data(), image->size());
}

// --- ChromiumAdapter --------------------------------------------------------------------------

void MediaPanelBridge::ws_loop() {
    while (!stop_.load()) {
        Bytes early;
        const int fd = ws_connect(early);
        if (fd >= 0) {
            std::fputs("[MediaCard] adapter=connected\n", stderr);
            {
                std::lock_guard<std::mutex> lk(mu_);
                connected_ = true;
                card_.on_car_connected();
            }
            ws_run(fd, std::move(early));
            ::close(fd);
            {
                std::lock_guard<std::mutex> lk(mu_);
                connected_ = false;
            }
            if (!stop_.load()) std::fputs("[MediaCard] adapter=lost\n", stderr);
        }
        pause_for(3000);
    }
}

int MediaPanelBridge::ws_connect(Bytes& early_data) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    set_timeouts(fd, 2);
    const sockaddr_in addr = loopback(ws_port_);
    uint8_t nonce[16];
    RAND_bytes(nonce, sizeof(nonce));
    const std::string hello = "GET / HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(ws_port_) +
                              "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " +
                              base64_encode(nonce, sizeof(nonce)) + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
    std::string reply;
    bool ok = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 && send_all(fd, hello);
    size_t end = std::string::npos;
    while (ok && (end = reply.find("\r\n\r\n")) == std::string::npos) {
        char buf[1024];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        ok = n > 0 && reply.size() < 8192;
        if (ok) reply.append(buf, static_cast<size_t>(n));
    }
    if (!ok || reply.compare(0, 13, "HTTP/1.1 101 ") != 0) {
        ::close(fd);
        return -1;
    }
    early_data.assign(reply.begin() + end + 4, reply.end());
    return fd;
}

void MediaPanelBridge::ws_run(int fd, Bytes rx) {
    if (!ws_receive(fd, rx)) return;
    while (!stop_.load()) {
        check_refused();
        std::vector<std::string> out;
        uint64_t deadline = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            out = card_.poll(now_ms());
            deadline = card_.next_deadline();
        }
        for (const auto& m : out) {
            if (!ws_send(fd, 0x1, reinterpret_cast<const uint8_t*>(m.data()), m.size())) return;
        }
        const uint64_t now = now_ms();
        int wait = kIdlePollMs;
        if (stop_at_ && now >= stop_at_) {
            // The car tells why it stopped only after it did, so ask once more.
            stop_at_ = 0;
            check_refused(true);
            std::lock_guard<std::mutex> lk(mu_);
            if (card_.state() == MediaCard::State::Off) std::fputs("[MediaCard] ignored the car's own stop\n", stderr);
            else press(core::MediaKey::Pause);
        }
        if (stop_at_ && (deadline == 0 || stop_at_ < deadline)) deadline = stop_at_;
        if (deadline != 0) wait = deadline > now ? std::min<int>(kIdlePollMs, static_cast<int>(deadline - now)) : 0;

        struct pollfd p[2] = {{fd, POLLIN, 0}, {wake_fd_, POLLIN, 0}};
        if (::poll(p, 2, wait) < 0 && errno != EINTR) return;
        if (p[1].revents & POLLIN) {
            uint64_t v = 0;
            const ssize_t r = ::read(wake_fd_, &v, sizeof(v));
            (void)r;
        }
        if (p[0].revents) {
            uint8_t buf[4096];
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) return;
            append_bytes(rx, buf, static_cast<size_t>(n));
            if (!ws_receive(fd, rx)) return;
        }
    }
}

bool MediaPanelBridge::ws_receive(int fd, Bytes& rx) {
    for (;;) {
        if (rx.size() < 2) return true;
        const uint8_t op = rx[0] & 0x0f;
        uint64_t len = rx[1] & 0x7f;
        size_t head = 2;
        if (len == 126) {
            if (rx.size() < 4) return true;
            len = read_u16_be(rx.data() + 2);
            head = 4;
        } else if (len == 127) {
            if (rx.size() < 10) return true;
            len = read_u64_be(rx.data() + 2);
            head = 10;
        }
        if ((rx[1] & 0x80) || len > (1u << 20)) return false; // servers never mask
        if (rx.size() < head + len) return true;
        const Bytes payload(rx.begin() + head, rx.begin() + head + len);
        rx.erase(rx.begin(), rx.begin() + head + len);

        if (op == 0x8) return false;
        if (op == 0x9 && !ws_send(fd, 0xa, payload.data(), payload.size())) return false;
        if (op != 0x1) continue;
        std::optional<core::MediaKey> key;
        bool ours = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            key = card_.on_car_message(std::string(payload.begin(), payload.end()), now_ms());
            ours = card_.state() == MediaCard::State::Owns;
        }
        // The pause button and the car's own refusal arrive as the same "stop". CarPlay music
        // does not use the car's connection, so a refusal must not pause the phone.
        if (key == core::MediaKey::Pause && ours && refused_) {
            check_refused(true);
            stop_at_ = now_ms() + kStopMs;
            continue;
        }
        std::lock_guard<std::mutex> lk(mu_);
        if (key && std::exchange(stop_at_, 0)) press(core::MediaKey::Pause); // keep the order
        if (key) press(*key);
    }
}

} // namespace allplay::media_panel
