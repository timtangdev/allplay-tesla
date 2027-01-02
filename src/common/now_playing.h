#pragma once

#include "iap2/wire.h"

#include <cstdint>
#include <string>
#include <vector>

namespace allplay {

// What the phone reports about the current track. Updates (0x5001) are partial:
// a field keeps its value until the phone sends it again.
struct NowPlaying {
    enum class Playback : uint8_t { Stopped, Playing, Paused, SeekForward, SeekBackward, Unknown = 255 };
    std::string title, artist, album, app;
    uint64_t trackId = 0;
    int artworkId = -1; // file transfer that carries the cover
    uint32_t durationMs = 0, elapsedMs = 0;
    bool hasElapsed = false;
    Playback playback = Playback::Unknown;
    uint64_t elapsedAtMs = 0; // monotonic time at which elapsedMs was received
};

// One tracker per authenticated iAP2 session.
class NowPlayingTracker {
    NowPlaying now_;

    static bool number(const core::iap2::Param& p, uint32_t& out) {
        bool ok = false;
        const auto value = core::iap2::paramU32(p, &ok);
        if (ok) out = value;
        return ok;
    }
    static void text(const core::iap2::Param& p, std::string& out) {
        bool ok = false;
        auto value = core::iap2::paramString(p, &ok);
        if (ok && value.size() <= 1024) out = std::move(value);
    }
    static void track(const core::iap2::Param& p, NowPlaying& out) {
        if (p.payload.size() != 8) return;
        uint64_t id = 0;
        for (uint8_t byte : p.payload) id = id << 8 | byte;
        if (id == out.trackId) return;
        // Length and position belong to the previous track.
        out.trackId = id;
        out.durationMs = out.elapsedMs = 0;
        out.hasElapsed = false;
    }

public:
    static constexpr uint16_t start = 0x5000, update = 0x5001, stop = 0x5002;

    // Track id, title, duration, album, artist and cover; status, elapsed time and app name.
    static core::iap2::Params request(bool artwork = true) {
        core::iap2::Params item, playback;
        for (int id : {0, 1, 4, 6, 12}) item.voidv(uint16_t(id));
        if (artwork) item.voidv(26);
        for (int id : {0, 1, 7}) playback.voidv(uint16_t(id));
        return core::iap2::Params().group(0, item).group(1, playback);
    }

    const NowPlaying& state() const { return now_; }

    // False when nothing usable was in the message. The state stays as it was.
    bool receive(const std::vector<uint8_t>& body, uint64_t nowMs) {
        using namespace core::iap2;
        std::vector<Param> groups, fields;
        if (!parseParams(body.data(), body.size(), &groups)) return false;
        auto next = now_;
        bool any = false;
        for (const auto& group : groups) {
            if (group.id > 1) continue;
            fields.clear();
            if (!parseParams(group.payload.data(), group.payload.size(), &fields)) return false;
            if (group.id == 0) {
                // First, whatever the order: it resets other fields.
                if (const auto* id = findParam(fields, 0)) track(*id, next);
            }
            for (const auto& f : fields) {
                if (group.id == 0) {
                    if (f.id == 1) text(f, next.title);
                    else if (f.id == 4) number(f, next.durationMs);
                    else if (f.id == 6) text(f, next.album);
                    else if (f.id == 12) text(f, next.artist);
                    else if (f.id == 26 && f.payload.size() == 1) next.artworkId = f.payload[0];
                    else if (f.id != 0) continue;
                } else {
                    if (f.id == 0) {
                        bool ok = false;
                        const auto value = paramU8(f, &ok);
                        if (ok) next.playback = value <= 4 ? NowPlaying::Playback(value)
                                                           : NowPlaying::Playback::Unknown;
                    } else if (f.id == 1) {
                        if (number(f, next.elapsedMs)) {
                            next.hasElapsed = true;
                            next.elapsedAtMs = nowMs;
                        }
                    } else if (f.id == 7) text(f, next.app);
                    else continue;
                }
                any = true;
            }
        }
        if (any) now_ = std::move(next);
        return any;
    }
};

} // namespace allplay
