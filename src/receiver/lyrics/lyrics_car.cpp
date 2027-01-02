// The parts of the lyrics service that need the car: HTTPS and X11.

#include "lyrics_service.h"

#include "layout_protocol.h"

#include <X11/Xlib.h>
#include <curl/curl.h>

#include <algorithm>
#include <cstdio>
#include <memory>

namespace allplay::lyrics {
namespace {
constexpr size_t kMaxAnswer = 2 * 1024 * 1024;

size_t receive(char* data, size_t size, size_t count, void* context) {
    auto& body = *static_cast<std::string*>(context);
    if (body.size() + size * count > kMaxAnswer) return 0;
    body.append(data, size * count);
    return size * count;
}

int progress(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return *static_cast<const std::atomic<bool>*>(context) ? 1 : 0;
}
} // namespace

LyricsService::Result LyricsService::fetchHttps(const std::string& url, std::string& body,
                                                const std::atomic<bool>& stop) {
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK) return Result::Failed;
    // One thread asks. Keeping the handle keeps the connection for the next question.
    thread_local std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    auto* c = curl.get();
    if (!c) return Result::Failed;
    curl_easy_reset(c);
    body.clear();
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_USERAGENT, "lyrics-client/1.0"); // nothing about the car or its owner
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    // The near ones answer soon or not at all.
    const bool near = url.rfind("https://lrclib.net/", 0) != 0;
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, near ? 3L : 6L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, near ? 8L : 15L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &stop);
    const auto code = curl_easy_perform(c);
    if (stop) return Result::Stopped;
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (code == CURLE_OK && status == 200) return Result::Ok;
    if (code == CURLE_OK && status == 404) { // not a song they know
        body.clear();
        return Result::Ok;
    }
    std::fprintf(stderr, "[Lyrics] request failed curl=%d http=%ld\n", int(code), status);
    return Result::Failed;
}

LyricsService::Show showOnRootWindow() {
    // Opened on the first call, which comes from the thread that keeps using it.
    std::shared_ptr<Display> display;
    return [display](const Shown& shown) mutable {
        if (!display) {
            auto* d = XOpenDisplay(nullptr);
            if (!d) return;
            display.reset(d, [](Display* open) { XCloseDisplay(open); });
        }
        auto* d = display.get();
        const auto atom = XInternAtom(d, ALLPLAY_LYRICS_ATOM, False);
        if (shown == Shown{}) {
            XDeleteProperty(d, DefaultRootWindow(d), atom);
        } else {
            std::string text = std::to_string(shown.state);
            const auto add = [&](const std::string& line) {
                text += '\n';
                size_t length = std::min(line.size(), size_t(ALLPLAY_LYRICS_LINE));
                while (length < line.size() && length && (line[length] & 0xc0) == 0x80) --length;
                for (const char ch : line.substr(0, length)) text += ch == '\n' || ch == '\r' ? ' ' : ch;
            };
            add(shown.song);
            for (const auto& line : shown.lines) add(line);
            XChangeProperty(d, DefaultRootWindow(d), atom, XInternAtom(d, "UTF8_STRING", False), 8, PropModeReplace,
                            reinterpret_cast<const unsigned char*>(text.data()), int(text.size()));
        }
        XFlush(d);
    };
}

} // namespace allplay::lyrics
