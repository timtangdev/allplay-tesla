#pragma once

#include "port/media.h"
#include <atomic>
#include <chrono>
#include <memory>

// An open PCM can outlive playback. Bridge short gaps between writes.
class PlaybackActivity {
    using Clock = std::chrono::steady_clock;
    const std::chrono::milliseconds grace;
    std::atomic<Clock::time_point> until{Clock::time_point{}};
public:
    explicit PlaybackActivity(std::chrono::milliseconds gap) : grace(gap) {}
    void written(Clock::time_point now = Clock::now()) {
        until.store(now + grace);
    }
    bool active(Clock::time_point now = Clock::now()) const { return now < until.load(); }
    void clear() { until.store(Clock::time_point{}); }
};

enum class MusicGate { Waiting, Open, Blocked };

struct AudioActivity {
    PlaybackActivity prompt{std::chrono::milliseconds(400)};
    // Demand is measured before the gate. Only successful writes own the wheel.
    PlaybackActivity demand{std::chrono::milliseconds(800)};
    std::atomic<MusicGate> gate{MusicGate::Open};
    // Allow two typical 384 ms AAC bursts before handing tracks back to QtCar.
    PlaybackActivity media{std::chrono::milliseconds(800)};
};

// An empty media device keeps the lab in decode-only mode. Without a separate
// mono prompt device the lab sends all streams to its stereo media device.
std::unique_ptr<core::IAudioOutput> makeAudioOutput(const char* media, const char* prompt,
                                                   bool cabin = false, AudioActivity* activity = nullptr);

// Only the receiver that successfully bound port 7000 may clean up on restart.
void recoverMediaRoute();

// Exercise only the named media PCM with digital silence, without a phone.
int checkMediaOutput();
