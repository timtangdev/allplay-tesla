#include "lyrics_service.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace allplay::lyrics {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr size_t kCache = 60;
constexpr int kAttempts = 3;

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}
} // namespace

void LyricsService::start() {
    if (showThread_.joinable()) return;
    stop_ = false;
    showThread_ = std::thread([this] { showLoop(); });
    lookupThread_ = std::thread([this] { lookupLoop(); });
}

void LyricsService::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = drop_ = true;
    }
    wake_.notify_all();
    if (showThread_.joinable()) showThread_.join();
    if (lookupThread_.joinable()) lookupThread_.join();
}

void LyricsService::configure(bool enabled, int delayMs) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (enabled && !enabled_) engine_.askAgain(); // a lookup may have been dropped
        enabled_ = enabled;
        delayMs_ = delayMs;
    }
    wake_.notify_all();
}

void LyricsService::calling(bool active) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (calling_ == active) return;
        calling_ = active;
    }
    wake_.notify_all();
}

void LyricsService::update(const Report& now) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        engine_.update(now, nowMs());
    }
    wake_.notify_all();
}

void LyricsService::clear() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        engine_.clear();
        job_.reset();
    }
    wake_.notify_all();
}

void LyricsService::showLoop() {
    Shown shown;
    if (show_) show_(shown); // whatever a previous process left behind
    std::unique_lock<std::mutex> lock(mu_);
    while (!stop_) {
        const auto now = nowMs();
        if (enabled_) {
            if (auto song = engine_.wanted(now)) {
                const auto hit = std::find_if(cache_.begin(), cache_.end(), [&](const auto& c) {
                    return c.song == *song && c.song.durationMs / 1000 == song->durationMs / 1000;
                });
                if (hit != cache_.end()) {
                    cache_.splice(cache_.begin(), cache_, hit);
                    engine_.found(*song, hit->lines, now, hit->why);
                } else {
                    job_ = std::move(song);
                    drop_ = true; // nobody waits for the previous one
                    wake_.notify_all();
                }
            }
        }
        const auto next = enabled_ && !calling_ ? engine_.lines(now, delayMs_) : Shown{};
        if (next != shown) {
            shown = next;
            lock.unlock();
            if (show_) show_(next);
            lock.lock();
            continue;
        }
        wake_.wait_for(lock, enabled_ ? 100ms : 1000ms);
    }
    lock.unlock();
    if (show_) show_({});
}

void LyricsService::lookupLoop() {
    std::unique_lock<std::mutex> lock(mu_);
    while (true) {
        wake_.wait(lock, [&] { return stop_ || job_; });
        if (stop_) return;
        const Song song = *job_;
        job_.reset();
        drop_ = false;
        for (int attempt = 1; attempt <= kAttempts && enabled_; ++attempt) {
            lock.unlock();
            const auto begin = Clock::now();
            Answer answer;
            const auto result = lookup(song, fetch_, drop_, answer);
            // Never the song: what somebody listens to does not belong in a log.
            std::fprintf(stderr, "[Lyrics] lookup result=%s source=%s lines=%zu candidates=%d ms=%lld attempt=%d\n",
                         result == Result::Stopped ? "dropped" : result == Result::Failed ? "failed" :
                         !answer.lines.empty() ? "found" :
                         answer.why == ALLPLAY_LYRICS_INSTRUMENTAL ? "instrumental" : "none",
                         answer.source, answer.lines.size(), answer.candidates,
                         (long long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count(),
                         attempt);
            lock.lock();
            if (stop_ || result == Result::Stopped) break;
            if (result == Result::Ok) {
                cache_.push_front({song, answer.lines, answer.why});
                if (cache_.size() > kCache) cache_.pop_back();
                engine_.found(song, std::move(answer.lines), nowMs(), answer.why);
                wake_.notify_all();
                break;
            }
            engine_.found(song, {}, nowMs(), answer.why);
            wake_.notify_all();
            // A garage or a tunnel. Try again while the song lasts.
            if (attempt < kAttempts && wake_.wait_for(lock, attempt == 1 ? 3s : 20s, [&] { return stop_ || job_; })) break;
        }
        if (stop_) return;
    }
}

} // namespace allplay::lyrics
