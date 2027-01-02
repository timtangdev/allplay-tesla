#pragma once

// From taylorosie13/allplay-tesla (MIT).

#include "cover_store.h"
#include "media_card.h"
#include "media_panel_compat.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace allplay::media_panel {

// Whether the car refuses streaming sources because it is online over cellular without a plan for
// them: 1 yes, 0 no, -1 unknown. Takes some 10 ms, a second at most.
int streaming_refused();

// Connects MediaCard to the car: a WebSocket client of ChromiumAdapter (ws://127.0.0.1:9001) and
// the HTTP server QtCar loads the covers from. Decides nothing itself.
class MediaPanelBridge {
public:
    explicit MediaPanelBridge(uint16_t cover_http_port = 18466, uint16_t adapter_ws_port = 9001,
                              std::function<int()> refused = {}, int refused_poll_ms = 2000);
    ~MediaPanelBridge();

    void set_enabled(bool enable);
    void start();
    void stop();

    // Off also while the car's media adapter is unreachable.
    MediaCard::State state();
    // Presses on the card, for the thread that talks to the phone.
    std::optional<core::MediaKey> take_key();

    void update_now_playing(const ::allplay::NowPlaying& info);
    void update_artwork(const Bytes& jpeg);
    void clear();

private:
    void http_loop();
    void serve_cover(int fd);
    void ws_loop();
    int ws_connect(Bytes& early_data);
    void ws_run(int fd, Bytes rx);
    bool ws_receive(int fd, Bytes& rx); // false = the connection is over
    void wake();
    void check_refused(bool at_once = false);
    void pause_for(int ms);
    void press(core::MediaKey key); // with the lock

    const uint16_t http_port_;
    const uint16_t ws_port_;
    CoverStore covers_;

    // Asked by the adapter's thread only
    const std::function<int()> refused_;
    const int refused_poll_ms_;
    uint64_t next_refused_ = 0;
    int allowed_in_a_row_ = 0;
    bool refused_known_ = false;
    uint64_t stop_at_ = 0; // when to pass on a stop, unless it turns out to be the car's own

    std::mutex mu_;
    MediaCard card_;
    std::deque<core::MediaKey> keys_;
    bool connected_ = false;

    std::atomic<bool> stop_{false};
    int wake_fd_ = -1;
    std::thread http_thread_;
    std::thread ws_thread_;
};

} // namespace allplay::media_panel
