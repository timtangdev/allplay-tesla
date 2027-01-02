#include "airplay/audio_stream.h"

#include "common/log.h"
#include "crypto/chacha20poly1305.h"
#include "crypto/hkdf.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace core::airplay {

namespace {
constexpr size_t kRtpHeader  = 12;
constexpr size_t kNonceTail  = 8;
constexpr size_t kMaxDatagram = 4096;
constexpr int    kTimeoutMs  = 50;  // bound TEARDOWN latency even when RTP is idle

// Lost packets. An AirPlay receiver can ask for them on the control port the
// phone named in SETUP: 80 d5 00 01, first sequence number, count (both BE16).
// The phone answers with type 0xd6, a 4-byte header and the original packet.
constexpr uint8_t  kResendAnswer = 0x56;      // payload type without the marker bit
constexpr size_t   kAnswerHeader = 4;
constexpr uint64_t kMaxMissing = 32;          // a longer jump is an outage or a new timeline
constexpr int      kMaxRequests = 2;
constexpr auto     kAskAgain = std::chrono::milliseconds(60);
// How long the packets behind a gap may wait. The music player keeps 160 ms
// in reserve, so a resent packet can still be in time.
constexpr auto     kResendWait = std::chrono::milliseconds(140);
constexpr auto     kReorderWait = std::chrono::milliseconds(45);
constexpr size_t   kMaxJitter = 8;            // packets behind a gap nobody was asked about
}  // namespace

AudioStream::AudioStream(core::IAudioOutput::Role role,
                         std::function<std::unique_ptr<core::IUdpSocket>()> makeUdp,
                         const std::vector<uint8_t>& sharedSecret,
                         const std::string& streamConnectionIdDecimal,
                         AudioCodec codec, int sampleRate, int channels,
                         core::IAudioOutput* output,
                         const core::UdpPeer& phone, uint16_t phoneControlPort)
    : codec_(codec), sampleRate_(sampleRate), channels_(channels), output_(output),
      phone_(phone), phoneControlPort_(phone.valid ? phoneControlPort : 0)
{
    const auto key = crypto::hkdfSha512(sharedSecret,
                                        "DataStream-Salt" + streamConnectionIdDecimal,
                                        "DataStream-Output-Encryption-Key", 32);
    std::copy(key.begin(), key.end(), key_.begin());

    std::string err;
    dataSock_ = makeUdp();
    if (!dataSock_ || !dataSock_->bind(0, &err)) {
        LOG_WARN("Audio data UDP bind failed: %s", err.c_str());
        return;
    }
    dataPort_ = dataSock_->port();

    controlSock_ = makeUdp();
    if (controlSock_) controlSock_->bind(0, &err);
    controlPort_ = controlSock_ ? controlSock_->port() : 0;

    if (output_) {
        ownedOutput_ = output_->makeStream(role);
        if (ownedOutput_) output_ = ownedOutput_.get();
        output_->configure(codec_, sampleRate_, channels_);
    }
    stop_.store(false);
    thread_ = std::thread([this] { run(); });
    LOG_INFO("Audio stream ready dataPort=%u controlPort=%u (codec=%d %dHz %dch)",
             dataPort_, controlPort_, int(codec_), sampleRate_, channels_);
}

AudioStream::~AudioStream() { stop(); }

void AudioStream::stop()
{
    if (stop_.exchange(true)) return;
    stopInput();
    if (thread_.joinable()) thread_.join();
    if (ownedOutput_) ownedOutput_->reset();
    if (dataSock_) dataSock_->close();
    if (controlSock_) controlSock_->close();
}

void AudioStream::run()
{
    uint8_t buf[kMaxDatagram];
    const bool resend = phoneControlPort_ && controlSock_;
    lastRx_ = Clock::now();

    while (!stop_.load()) {
        // The phone also reports its clock here. Read everything, so that an
        // answer never finds a full socket buffer.
        for (int i = 0; resend && i < 64; ++i) {
            const int n = controlSock_->recv(buf, sizeof buf, 0);
            if (n <= 0) break;
            if (size_t(n) > kAnswerHeader && (buf[1] & 0x7f) == kResendAnswer)
                receive(buf + kAnswerHeader, size_t(n) - kAnswerHeader, true);
        }
        const auto now = Clock::now();
        release(now);
        requestMissing(now);

        int timeout = missing_.empty() ? kTimeoutMs : 5;
        if (!pending_.empty()) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(gapDeadline() - now).count();
            timeout = int(std::clamp<long long>(left, 0, timeout));
        }
        const int n = dataSock_->recv(buf, sizeof buf, timeout);
        if (n <= 0) continue;   // timeout/closed
        if (resend && size_t(n) > kAnswerHeader && (buf[1] & 0x7f) == kResendAnswer)
            receive(buf + kAnswerHeader, size_t(n) - kAnswerHeader, true);
        else
            receive(buf, size_t(n), false);
    }
    if (lost_)
        LOG_INFO("Audio packets lost=%u requests=%u recovered=%u", lost_, requests_, recovered_);
}

void AudioStream::receive(const uint8_t* buf, size_t n, bool again)
{
    // wire = [12B RTP header][ciphertext][16B tag][8B nonce]
    if (n < kRtpHeader + 16 + kNonceTail) return;
    const uint16_t raw = uint16_t((buf[2] << 8) | buf[3]);   // RTP sequence number (for reordering)
    const uint64_t seq = extend(raw);
    if (again && !missing_.count(seq)) return;   // a second copy, or already played over

    std::array<uint8_t, 12> nonce{};
    std::memcpy(nonce.data() + 4, buf + n - kNonceTail, kNonceTail);   // 4 zero + trailing 8B

    const size_t ctLen = n - kRtpHeader - kNonceTail;                  // ciphertext + tag
    std::vector<uint8_t> pt;
    if (!crypto::chachaOpen(key_.data(), nonce,
                            buf + 4, 8,             // AAD = header[4..12] (timestamp+SSRC)
                            buf + kRtpHeader, ctLen,
                            &pt))
        return;   // authentication failed (drop packet, non-fatal)

    const auto now = Clock::now();
    lastPacket_.store(now.time_since_epoch().count());
    const uint32_t sample = (uint32_t(buf[4]) << 24) | (uint32_t(buf[5]) << 16) |
                            (uint32_t(buf[6]) << 8) | uint32_t(buf[7]);
    if (!again) {
        // Receive gap watchdog: an AAC frame is ~21ms, so >80ms between two frames means the phone cannot keep up
        // (or our thread got preempted). This is the most direct evidence of "stuttering" — log the gap and sequence delta
        // to distinguish "network arrived late" from "decoding/sound card cannot keep up".
        const auto gapMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastRx_).count();
        lastRx_ = now;
        if (gapMs > 80 && gapLogs_ < 40) {
            ++gapLogs_;
            LOG_WARN("Audio receive gap %lldms (seq %u, missing %lld)", (long long)gapMs, unsigned(raw),
                     haveSeq_ ? (long long)(int64_t(seq - newest_) - 1) : 0LL);
        }
        if (!pt.empty()) {
            if (++audioPkts_ == 1) {
                LOG_INFO("Audio packet #1 payload=%zuB", pt.size());
            } else if (audioPkts_ % 500 == 0) {
                LOG_INFO("Audio packet #%llu payload=%zuB sample=%u", (unsigned long long)audioPkts_,
                         pt.size(), sample);
            }
        }
    }
    deliver(pt.data(), pt.size(), sample, seq, now);
}

uint64_t AudioStream::extend(uint16_t seq) const
{
    // Start high enough for a packet from before the first one. The signed
    // delta handles both wraparound and reordering.
    if (!haveSeq_) return (uint64_t(1) << 32) + seq;
    return newest_ + int64_t(int16_t(uint16_t(seq - uint16_t(newest_))));
}

void AudioStream::deliver(const uint8_t* payload, size_t len, uint32_t sample, uint64_t seq,
                          Clock::time_point now)
{
    if (!haveSeq_) {
        haveSeq_ = true;
        nextSeq_ = newest_ = seq;
    }
    if (seq < nextSeq_) return;   // arrived too late (already played), drop

    if (missing_.erase(seq)) ++recovered_;
    if (seq > newest_) {
        const uint64_t gap = seq - newest_ - 1;
        lost_ += unsigned(gap);
        if (phoneControlPort_ && gap <= kMaxMissing && missing_.size() + gap <= kMaxMissing)
            for (uint64_t s = newest_ + 1; s < seq; ++s) missing_[s] = {now, {}, 0};
        newest_ = seq;
    }
    pending_.try_emplace(seq, Pkt{std::vector<uint8_t>(payload, payload + len), sample, now});
    release(now);
    requestMissing(now);
}

AudioStream::Clock::time_point AudioStream::gapDeadline() const
{
    // Measured from the packet that has waited longest. A late one in front
    // of it must not start the wait again.
    auto oldest = pending_.begin()->second.arrival;
    for (const auto& p : pending_) oldest = std::min(oldest, p.second.arrival);
    return oldest + (missing_.count(nextSeq_) ? kResendWait : kReorderWait);
}

void AudioStream::release(Clock::time_point now)
{
    while (!pending_.empty()) {
        auto it = pending_.begin();
        if (it->first != nextSeq_) {
            const size_t limit = missing_.count(nextSeq_) ? kMaxMissing : kMaxJitter;
            if (pending_.size() <= limit && now < gapDeadline()) break;
        }
        if (output_) output_->feed(it->second.payload.data(), it->second.payload.size(), it->second.sample);
        // Pair the RTP sample and wall time at delivery, not at the next /feedback poll.
        {
            std::lock_guard<std::mutex> lock(timingMutex_);
            timing_ = {it->second.sample, std::chrono::system_clock::now()};
        }
        nextSeq_ = it->first + 1;
        pending_.erase(it);
        missing_.erase(missing_.begin(), missing_.lower_bound(nextSeq_));
    }
}

void AudioStream::requestMissing(Clock::time_point now)
{
    for (auto it = missing_.begin(); it != missing_.end();) {
        const auto due = [&](const Missing& m) {
            return m.requests < kMaxRequests && (!m.requests || now - m.asked >= kAskAgain);
        };
        if (!due(it->second)) { ++it; continue; }
        // Neighbours share one request.
        const uint64_t first = it->first;
        uint64_t count = 0;
        for (; it != missing_.end() && it->first == first + count && due(it->second); ++it, ++count) {
            it->second.asked = now;
            ++it->second.requests;
        }
        const uint8_t request[] = {0x80, 0xd5, 0x00, 0x01, uint8_t(first >> 8), uint8_t(first),
                                   uint8_t(count >> 8), uint8_t(count)};
        ++requests_;
        controlSock_->sendTo(phone_, phoneControlPort_, request, sizeof request);
    }
}

}  // namespace core::airplay
