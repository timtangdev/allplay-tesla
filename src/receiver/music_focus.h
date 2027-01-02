#pragma once

#include "audio_output.h"
#include "media_route.h"
#include "steering_controls.h"

// From leeyxq/allplay-tesla (2d959fc, MIT).
namespace allplay {

// Who holds the car's media card. Absent: the card is off or unreachable.
enum class CardUse { Absent, Free, Phone, Car };

// Owned by the receiver pump. A continuous phone stream gets one chance to
// take focus. PCM still arriving after a pause must not win it straight back.
class MusicFocus {
    using Clock = std::chrono::steady_clock;
    enum class Phase { Idle, Claiming, Checking, Playing, Blocked };
    Phase phase = Phase::Idle;
    Clock::time_point deadline{};
    NativePlayback native = NativePlayback::Unknown;
    bool checked = false, pausePending = false, cardHeld = false;
public:
    void detachControls() {
        // Projection and the audio stream can outlive the control channel.
        // Never reissue a toggle or a pending HID press to its replacement.
        if (phase == Phase::Checking)
            phase = native == NativePlayback::Playing ? Phase::Blocked : Phase::Playing;
        native = NativePlayback::Unknown;
        pausePending = false;
    }

    void sample(NativePlayback value, bool checkedStart) {
        if (phase == Phase::Checking && !checkedStart) return;
        if (phase == Phase::Checking && native == NativePlayback::Playing &&
            value == NativePlayback::Unknown) return;
        native = value;
        checked = checkedStart;
    }

    MediaSource update(AudioActivity& audio, NativeMusicMonitor::Observation route,
                       bool demand, bool linked, Clock::time_point now = Clock::now(),
                       CardUse card = CardUse::Absent) {
        if (!linked) detachControls();
        if (card == CardUse::Phone) {
            // The car already switched to our card. It reports that as its own
            // playback, which must not pause the phone. The wheel stays with
            // the phone while it is paused, too.
            phase = Phase::Playing;
            native = NativePlayback::Unknown;
            pausePending = false;
            cardHeld = true;
            audio.gate = MusicGate::Open;
            return MediaSource::CarPlay;
        }
        if (card == CardUse::Car) {
            // The user chose another source. The card sends the pause.
            phase = Phase::Blocked;
            pausePending = cardHeld = false;
            audio.gate = MusicGate::Blocked;
            audio.media.clear();
            return MediaSource::QtCar;
        }
        if (cardHeld) {
            // Whatever the car reported so far was about our card.
            cardHeld = false;
            phase = Phase::Idle;
            native = NativePlayback::Unknown;
        }
        if (!demand) {
            phase = Phase::Idle;
            pausePending = false;
            audio.gate = MusicGate::Waiting;
            return native == NativePlayback::Playing ||
                   (native == NativePlayback::Unknown && route.selected)
                   ? MediaSource::QtCar : MediaSource::Idle;
        }
        if (phase == Phase::Idle) {
            audio.gate = MusicGate::Waiting;
            // A free card is about to be taken: the phone reports its playback
            // around the time the audio starts. Ask the car only after that.
            phase = card == CardUse::Free ? Phase::Claiming : linked ? Phase::Checking : Phase::Playing;
            checked = false;
            native = NativePlayback::Unknown;
            deadline = now + std::chrono::milliseconds(600);
        }
        if (phase == Phase::Claiming) {
            if (card == CardUse::Free && now < deadline) return MediaSource::Idle;
            phase = linked ? Phase::Checking : Phase::Playing;
            checked = false;
            native = NativePlayback::Unknown;
            deadline = now + std::chrono::milliseconds(600);
        }
        const bool occupied = native == NativePlayback::Playing ||
            (native == NativePlayback::Unknown && route.known && route.selected);
        if (phase == Phase::Checking) {
            // Ignore pre-claim snapshots. When a real pause was requested,
            // wait for it to take effect before letting any music through.
            if (linked && (!checked || native == NativePlayback::Playing) && now < deadline)
                return MediaSource::Starting;
            phase = Phase::Playing;
        }
        if (phase == Phase::Playing && occupied) {
            phase = Phase::Blocked;
            pausePending = true;
        }
        if (phase == Phase::Blocked) {
            audio.gate = MusicGate::Blocked;
            audio.media.clear();
            return MediaSource::QtCar;
        }
        // When nobody can tell what the car plays, CarPlay stays audible.
        audio.gate = MusicGate::Open;
        return audio.media.active(now) ? MediaSource::CarPlay : MediaSource::Idle;
    }

    bool takePause() {
        if (!pausePending) return false;
        pausePending = false;
        return true;
    }
};
} // namespace allplay
