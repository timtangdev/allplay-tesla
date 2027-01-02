#pragma once

// From taylorosie13/allplay-tesla (MIT).

#include "cover_store.h"
#include "media_card.h"
#include "media_panel_compat.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace allplay::media_panel {

// Connects MediaCard to the car: a WebSocket client of ChromiumAdapter (ws://127.0.0.1:9001) and
// the HTTP server QtCar loads the covers from. Decides nothing itself.
class MediaPanelBridge {
public:
    explicit MediaPanelBridge(uint16_t cover_http_port = 18466, uint16_t adapter_ws_port = 9001);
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
    void pause_for(int ms);

    const uint16_t http_port_;
    const uint16_t ws_port_;
    CoverStore covers_;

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
