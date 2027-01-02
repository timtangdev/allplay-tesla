#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

// The gap repair and the growing reserve come from leeyxq/allplay-tesla (MIT).
namespace music_buffer {
using Clock = std::chrono::steady_clock;
constexpr unsigned samplesPerMs = 48 * 2;   // stereo at 48 kHz

// The phone sends music in batches of 18 AAC packets, 384 ms at 48 kHz. What
// protects playback is the time between the end of one batch and the first
// sample played from it: the next batch may be that much late. The first batch
// of a song can trickle in, so count from its last packet, not from its first.
struct Reserve {
    static constexpr unsigned normal = 160, most = 240, batchMs = 384, trickle = 240;
    static constexpr auto calm = std::chrono::seconds(30);
    unsigned holdMs = normal;
    Clock::time_point changed{};

    // `begin`: music became available. `last`: the latest packet.
    bool ready(Clock::time_point now, Clock::time_point begin, Clock::time_point last,
               unsigned queuedMs) const {
        const auto hold = std::chrono::milliseconds(holdMs);
        if (now - last >= hold || queuedMs >= batchMs + holdMs) return true;
        // The first packets of a song can arrive no faster than they play, the
        // rest of the batch follows at once. Starting on those alone ran dry
        // 405 ms later, just before the second batch. A phone that really
        // sends in real time starts here, with enough in hand.
        return now - begin >= hold + std::chrono::milliseconds(trickle);
    }
    void underrun(Clock::time_point now) {
        if (changed != Clock::time_point{} && now - changed < calm) holdMs = std::min(most, holdMs + 40);
        changed = now;
    }
    void steady(Clock::time_point now) {
        if (holdMs == normal || now - changed < calm) return;
        holdMs = std::max(normal, holdMs - 40);
        changed = now;
    }
};

// RTP counts samples per input channel. Only bridge short, integral AAC-LC
// gaps; a seek, a timestamp reset or a long outage must never grow the queue.
struct Gap {
    uint32_t next = 0;
    bool valid = false;
    int16_t tail[2]{};
    unsigned fill(std::vector<int16_t>& pcm, uint32_t sample, int count, int hz) {
        if (pcm.size() < 2 || hz <= 0) return 0;
        const uint32_t missing = sample - next;
        const bool bridge = valid && count == 1024 && missing && missing <= 3*1024 && missing % 1024 == 0;
        next = sample + count;
        valid = count == 1024;
        if (bridge) {
            const size_t frames = (missing * 48000u + hz/2) / hz;
            const int fade = int(std::min<size_t>(240, pcm.size()/2));
            pcm.insert(pcm.begin(), frames*2, 0);
            for (int i = 0; i < fade; ++i) {
                for (int c = 0; c < 2; ++c) {
                    pcm[2*i+c] = int16_t(int(tail[c]) * (fade-1-i) / fade);
                    auto& v = pcm[2*(frames+i)+c];
                    v = int16_t(int(v) * (i+1) / fade);
                }
            }
        }
        tail[0] = pcm[pcm.size()-2];
        tail[1] = pcm.back();
        return bridge ? missing / 1024 : 0;
    }
};
} // namespace music_buffer
