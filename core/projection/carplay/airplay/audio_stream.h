/**
 * @file   audio_stream.h
 * @brief  CarPlay audio stream (RTP/RTCP over UDP)
 * @author blt
 */

// ============================================================================
// core/airplay/audio_stream.h - CarPlay audio stream (RTP/RTCP over UDP)
// ============================================================================
// Wire layout (per the AirPlay protocol): one RTP packet = [12B RTP header][ciphertext][16B tag][8B nonce].
//   AAD   = RTP header bytes 4..12 (timestamp + SSRC, 8 bytes)
//   nonce = 4 zero bytes + last 8 bytes little-endian
//   key   = HKDF-SHA512(shared, "DataStream-Salt"+streamConnectionID,
//                       "DataStream-Output-Encryption-Key", 32) (same derivation as the screen stream)
#pragma once

#include "airplay/audio_uplink.h"
#include "port/media.h"
#include "port/udp.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cstddef>

namespace core::airplay {

class AudioStream {
public:
    AudioStream(core::IAudioOutput::Role role,
                std::function<std::unique_ptr<core::IUdpSocket>()> makeUdp,
                const std::vector<uint8_t>& sharedSecret,
                const std::string& streamConnectionIdDecimal,
                AudioCodec codec, int sampleRate, int channels,
                core::IAudioOutput* output,
                const core::UdpPeer& phone = {}, uint16_t phoneControlPort = 0);
    ~AudioStream();
    AudioStream(const AudioStream&) = delete;

    uint16_t dataPort() const { return dataPort_; }
    uint16_t controlPort() const { return controlPort_; }
    int sampleRate() const { return sampleRate_; }
    struct Timing {
        uint32_t sample = 0;
        std::chrono::system_clock::time_point delivered{};
    };
    Timing timing() const {
        std::lock_guard<std::mutex> lock(timingMutex_);
        return timing_;
    }
    /// Arrival of the last authenticated packet, or the epoch before the first one.
    std::chrono::steady_clock::time_point lastPacket() const {
        return std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(lastPacket_.load()));
    }
    void stop();
    void prepareInput(core::MakeAudioInput make, const core::UdpPeer& peer,
                      const bplist::NodePtr& setup, const std::vector<uint8_t>& secret) {
        input_ = AudioUplink::prepare(make, peer, *dataSock_, setup, secret);
    }
    void startInput() { if (input_) input_->start(); }
    void pauseInput() { if (input_) input_->pause(); }
    void stopInput() { input_.reset(); }

private:
    using Clock = std::chrono::steady_clock;
    void run();
    /// Decrypt one RTP packet and put it in order. A packet sent again is only taken while it is missing.
    void receive(const uint8_t* packet, size_t len, bool again);

    /// RTP reordering: buffer a few packets by sequence number and emit them in order (AAC/Opus decoding is sensitive to reordering).
    void deliver(const uint8_t* payload, size_t len, uint32_t sample, uint64_t seq, Clock::time_point now);
    /// Emit what is in order, and step over a gap once it has waited long enough.
    void release(Clock::time_point now);
    uint64_t extend(uint16_t seq) const;   ///< 16-bit RTP sequence number -> 64-bit, relative to the newest packet
    void requestMissing(Clock::time_point now);
    Clock::time_point gapDeadline() const;

    std::unique_ptr<core::IUdpSocket> dataSock_, controlSock_;
    std::unique_ptr<AudioUplink> input_;
    std::array<uint8_t, 32> key_{};
    AudioCodec codec_;
    int sampleRate_ = 48000, channels_ = 1;
    mutable std::mutex timingMutex_;
    Timing timing_;
    std::unique_ptr<core::IAudioOutput> ownedOutput_;
    core::IAudioOutput* output_ = nullptr;
    uint16_t dataPort_ = 0, controlPort_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;

    std::atomic<Clock::rep> lastPacket_{0};

    // Reorder state (accessed only by the run thread)
    struct Pkt { std::vector<uint8_t> payload; uint32_t sample = 0; Clock::time_point arrival; };
    std::map<uint64_t, Pkt> pending_;   // extended sequence number -> packet
    uint64_t nextSeq_ = 0;              // next extended sequence number to emit
    uint64_t newest_ = 0;               // highest extended sequence number seen
    bool     haveSeq_ = false;

    // Lost packets that the phone was asked to send again (run thread only).
    struct Missing { Clock::time_point since, asked; int requests = 0; };
    const core::UdpPeer phone_;
    const uint16_t phoneControlPort_;
    std::map<uint64_t, Missing> missing_;
    unsigned lost_ = 0, recovered_ = 0, requests_ = 0;

    // Receive gap log (run thread only)
    Clock::time_point lastRx_{};
    int gapLogs_ = 0;
    uint64_t audioPkts_ = 0;
};

}  // namespace core::airplay
