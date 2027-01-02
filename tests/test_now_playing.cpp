// Now playing (0x5000/0x5001) on the projection link, with an in-memory phone.
#include "artwork.h"
#include "location.h"
#include "location_link.h"
#include "now_playing.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

#define CHECK(test) do { if (!(test)) { \
    std::fprintf(stderr, "now playing test failed on line %d: %s\n", __LINE__, #test); \
    std::abort(); \
} } while (false)

namespace {
using namespace core::iap2;
using namespace std::chrono_literals;
using allplay::NowPlaying;
using Media = allplay::NowPlayingTracker;
using Bytes = std::vector<uint8_t>;

Params track(const char* title, const char* artist, uint32_t duration)
{
    return Params().str(1, title).u32(4, duration).str(12, artist);
}

void parsing()
{
    Media m;
    CHECK(!m.receive({}, 1) && !m.state().hasElapsed);
    CHECK(m.receive(Params().group(0, track("告白气球", "周杰伦", 215000))
                            .group(1, Params().u8(0, 1).u32(1, 1200).str(7, "汽水音乐")).encode(), 50));
    CHECK(m.state().title == "告白气球" && m.state().artist == "周杰伦" && m.state().app == "汽水音乐");
    CHECK(m.state().durationMs == 215000 && m.state().elapsedMs == 1200 && m.state().elapsedAtMs == 50);
    CHECK(m.state().playback == NowPlaying::Playback::Playing);

    // Partial updates keep the rest.
    CHECK(m.receive(Params().group(1, Params().u32(1, 2200)).encode(), 60));
    CHECK(m.state().title == "告白气球" && m.state().elapsedMs == 2200 && m.state().elapsedAtMs == 60);
    CHECK(m.receive(Params().group(1, Params().u8(0, 2)).encode(), 70));
    CHECK(m.state().playback == NowPlaying::Playback::Paused && m.state().elapsedAtMs == 60);

    // Unknown groups and fields do not count; damaged messages change nothing.
    CHECK(!m.receive(Params().group(9, Params().u8(0, 1)).group(0, Params().u8(3, 1)).encode(), 80));
    auto cut = Params().group(0, track("other", "other", 1)).encode();
    cut.pop_back();
    CHECK(!m.receive(cut, 80));
    Params bad; // a good field followed by a damaged group
    bad.group(0, track("other", "other", 1)).bytes(1, {0, 9, 0});
    CHECK(!m.receive(bad.encode(), 80));
    CHECK(m.state().title == "告白气球" && m.state().durationMs == 215000);
    // Wrong sizes and an overlong title are ignored.
    m.receive(Params().group(0, Params().u8(4, 1).str(1, std::string(2000, 'x'))).encode(), 90);
    CHECK(m.state().title == "告白气球" && m.state().durationMs == 215000);
}

// A new track id drops the length and position of the old one, wherever it sits.
void tracks()
{
    Media m;
    CHECK(m.receive(Params().group(0, track("a", "b", 1000).str(6, "album").bytes(0, {0, 0, 0, 0, 0, 0, 0, 1})
                                           .bytes(26, {130}))
                            .group(1, Params().u32(1, 900)).encode(), 5));
    CHECK(m.state().trackId == 1 && m.state().durationMs == 1000 && m.state().elapsedMs == 900);
    CHECK(m.state().album == "album" && m.state().artworkId == 130);
    CHECK(m.receive(Params().group(0, Params().bytes(0, {0, 0, 0, 0, 0, 0, 1, 2})).encode(), 6));
    CHECK(m.state().trackId == 0x102 && !m.state().durationMs && !m.state().hasElapsed);
    CHECK(m.receive(Params().group(0, Params().u32(4, 7000).bytes(0, {0, 0, 0, 0, 0, 0, 0, 3})).encode(), 7));
    CHECK(m.state().trackId == 3 && m.state().durationMs == 7000 && m.state().title == "a");
}

using Art = allplay::ArtworkTransfer;
using Replies = std::vector<Art::Reply>;

Bytes setup(uint8_t id, uint64_t size)
{
    Bytes p{id, Art::Setup};
    for (int i = 7; i >= 0; --i) p.push_back(uint8_t(size >> (8 * i)));
    return p;
}

void artwork()
{
    const Bytes jpeg{0xff, 0xd8, 1, 2, 3, 4};
    Art a;
    // Announced before the update that names it.
    CHECK(a.receive(setup(128, 6)).empty() && a.takeReplies().empty());
    a.expect(128);
    CHECK((a.takeReplies() == Replies{{128, Art::Start}}));
    CHECK(a.receive({128, Art::First, 0xff, 0xd8, 1}).empty());
    CHECK(a.receive({128, Art::Data, 2, 3}).empty());
    CHECK(a.receive({128, Art::Last, 4}) == jpeg);
    CHECK((a.takeReplies() == Replies{{128, Art::Success}}));
    // Named first, in one packet, with the type spelled out.
    a.expect(129);
    auto typed = setup(129, 6);
    typed.insert(typed.end(), {0, 2});
    a.receive(typed);
    CHECK(a.receive({129, Art::Only, 0xff, 0xd8, 1, 2, 3, 4}) == jpeg);
    CHECK((a.takeReplies() == Replies{{129, Art::Start}, {129, Art::Success}}));
    // The next song starts while the cover still loads.
    a.expect(130);
    a.receive(setup(130, 6));
    a.receive({130, Art::First, 0xff, 0xd8});
    a.receive(setup(131, 6));
    a.receive(setup(132, 6));
    a.takeReplies();
    a.expect(132);
    CHECK((a.takeReplies() == Replies{{130, Art::Cancel}, {131, Art::Cancel}, {132, Art::Start}}));
    CHECK(a.receive({130, Art::Last, 1}).empty());
    CHECK((a.takeReplies() == Replies{{130, Art::Cancel}}));
    CHECK(a.receive({132, Art::Only, 0xff, 0xd8, 1, 2, 3, 4}) == jpeg);
    a.takeReplies();
    // Too short, no JPEG, more than announced, no first packet, cancelled by the phone.
    auto refused = [&](const std::vector<Bytes>& packets, Art::Kind answer) {
        a.receive(setup(132, 6));
        for (const auto& p : packets) CHECK(a.receive(p).empty());
        const auto replies = a.takeReplies();
        CHECK(replies.size() == 2 && replies[1][1] == answer);
    };
    refused({{132, Art::Only, 0xff, 0xd8, 1}}, Art::Failure);
    refused({{132, Art::Only, 1, 2, 3, 4, 5, 6}}, Art::Failure);
    refused({{132, Art::First, 0xff, 0xd8, 1, 2}, {132, Art::Data, 1, 2, 3}}, Art::Cancel);
    refused({{132, Art::Data, 0xff, 0xd8}}, Art::Cancel);
    refused({{132, Art::Cancel}, {132, Art::First, 0xff}}, Art::Cancel);
    // Wrong size, an id of ours, other file types and damaged packets.
    auto other = setup(132, 6);
    other.insert(other.end(), {0, 3});
    for (const auto& p : {setup(132, 0), setup(132, Art::limit + 1), setup(12, 6), other, Bytes{132, Art::Setup, 1}}) {
        a.receive(p);
        const auto replies = a.takeReplies();
        CHECK(replies.size() == 1 && replies[0][1] == Art::Cancel);
    }
    CHECK(a.receive({}).empty() && a.receive({132}).empty() && a.takeReplies().empty());
}

std::vector<uint16_t> ids(const std::vector<Param>& identity, uint16_t field)
{
    const auto* p = findParam(identity, field);
    CHECK(p && p->payload.size() % 2 == 0);
    std::vector<uint16_t> out;
    for (size_t i = 0; i < p->payload.size(); i += 2)
        out.push_back(uint16_t(p->payload[i] << 8 | p->payload[i + 1]));
    return out;
}
bool has(const std::vector<uint16_t>& list, uint16_t id)
{
    return std::count(list.begin(), list.end(), id) == 1;
}

void session(bool accept)
{
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Bytes> packets;
    std::vector<NowPlaying> seen;
    std::vector<Bytes> covers;

    WirelessTriggerConfig cfg;
    cfg.locationFix = [](allplay::LocationFix&) { return false; };
    cfg.projectionServices.phone = [](allplay::PhoneState) {};
    cfg.projectionServices.nowPlaying = [&](const NowPlaying& now) {
        std::lock_guard<std::mutex> lk(mutex);
        seen.push_back(now);
        changed.notify_all();
    };
    cfg.projectionServices.artwork = [&](const Bytes& jpeg) {
        std::lock_guard<std::mutex> lk(mutex);
        covers.push_back(jpeg);
        changed.notify_all();
    };
    allplay::LocationLink link(cfg, [] { return 5; }, [&](const Bytes& data, uint64_t) {
        std::lock_guard<std::mutex> lk(mutex);
        packets.push_back(data);
        changed.notify_all();
        return true;
    }, true);

    LinkConfig config;
    config.initiator = false;
    config.maxAcknowledgements = 1;
    LinkEngine phone(config);
    CsmFramer framer;
    phone.start(0);
    auto flush = [&] { Bytes out; if (phone.takeOutput(&out)) link.feed(out); };
    auto send = [&](uint16_t id, const Params& params = {}) {
        CHECK(phone.sendControl(csmFrame(id, params.encode()), 0));
        flush();
    };
    auto receive = [&] {
        std::unique_lock<std::mutex> lk(mutex);
        CHECK(changed.wait_for(lk, 5s, [&] { return !packets.empty(); }));
        const auto data = std::move(packets.front());
        packets.pop_front();
        lk.unlock();
        phone.feed(data.data(), data.size(), 0);
        CHECK(!phone.dead());
        flush();
    };
    auto message = [&](uint16_t& id) {
        Bytes body, data;
        while (!framer.next(&id, &body)) {
            if (!phone.nextControl(&data)) { receive(); continue; }
            framer.feed(data.data(), data.size());
        }
        std::vector<Param> params;
        CHECK(parseParams(body.data(), body.size(), &params));
        return params;
    };
    auto expect = [&](uint16_t want) { uint16_t id = 0; auto p = message(id); CHECK(id == want); return p; };

    flush();
    while (!phone.ready()) receive();
    send(0x1d00);
    auto identity = expect(0x1d01);
    CHECK(has(ids(identity, 6), Media::start) && has(ids(identity, 6), Media::stop));
    CHECK(has(ids(identity, 7), Media::update));
    if (!accept) {
        send(0x1d03, Params().voidv(6));
        identity = expect(0x1d01);
        CHECK(!has(ids(identity, 6), Media::start) && !has(ids(identity, 6), Media::stop));
        CHECK(!has(ids(identity, 7), Media::update));
    }
    // Calls and navigation stay on offer in both cases.
    CHECK(has(ids(identity, 6), 0x4154) && has(ids(identity, 6), 0x5200) && findParam(identity, 30));

    // Nothing is taken from the phone before the subscription.
    send(Media::update, Params().group(0, track("early", "early", 1)));
    send(0x1d02);
    send(0xaa05);
    std::vector<uint16_t> subscriptions;
    for (int i = 0; i < (accept ? 3 : 2); ++i) {
        uint16_t id = 0;
        const auto params = message(id);
        subscriptions.push_back(id);
        if (id != Media::start) continue;
        CHECK(params.size() == 2 && params[0].id == 0 && params[1].id == 1);
        std::vector<Param> fields;
        CHECK(parseParams(params[0].payload.data(), params[0].payload.size(), &fields));
        CHECK(fields.size() == 6 && findParam(fields, 0) && findParam(fields, 1) && findParam(fields, 4) &&
              findParam(fields, 6) && findParam(fields, 12) && findParam(fields, 26));
        CHECK(parseParams(params[1].payload.data(), params[1].payload.size(), &fields));
        CHECK(fields.size() == 3 && findParam(fields, 0) && findParam(fields, 1) && findParam(fields, 7));
    }
    CHECK(has(subscriptions, 0x5200) && has(subscriptions, 0x4154));
    CHECK(has(subscriptions, Media::start) == accept);

    send(Media::update, Params().group(0, track("起风了", "买辣椒也用券", 312000))
                                .group(1, Params().u8(0, 1).u32(1, 40)));
    send(Media::update, Params().group(1, Params().u32(1, 1040)));
    if (accept) {
        // The cover travels on its own session and never reaches the message parser.
        Bytes jpeg(150000, 0x40), packet;
        jpeg[0] = 0xff;
        jpeg[1] = 0xd8;
        auto file = [&](const Bytes& data) { CHECK(phone.sendFile(data, 0)); flush(); };
        auto answer = [&](Art::Kind kind) {
            while (!phone.nextFile(&packet)) receive();
            CHECK((packet == Bytes{140, kind}));
        };
        file(setup(140, jpeg.size()));
        send(Media::update, Params().group(0, Params().bytes(26, {140})));
        answer(Art::Start);
        Bytes first{140, Art::First}, last{140, Art::Last};
        first.insert(first.end(), jpeg.begin(), jpeg.begin() + 60000);
        file(first);
        Bytes middle{140, Art::Data};
        middle.insert(middle.end(), jpeg.begin() + 60000, jpeg.begin() + 120000);
        file(middle);
        last.insert(last.end(), jpeg.begin() + 120000, jpeg.end());
        file(last);
        answer(Art::Success);
        std::unique_lock<std::mutex> lk(mutex);
        CHECK(changed.wait_for(lk, 5s, [&] { return covers.size() == 1; }) && covers[0] == jpeg);
    }
    std::unique_lock<std::mutex> lk(mutex);
    if (accept) {
        CHECK(changed.wait_for(lk, 5s, [&] { return seen.size() == 3; }));
        CHECK(seen[0].title == "起风了" && seen[1].artist == "买辣椒也用券" && seen[1].elapsedMs == 1040);
    } else {
        CHECK(!changed.wait_for(lk, 300ms, [&] { return !seen.empty(); }));
    }
}
} // namespace

int main()
{
    parsing();
    tracks();
    artwork();
    session(true);
    session(false);
    std::puts("Now playing tests passed");
}
