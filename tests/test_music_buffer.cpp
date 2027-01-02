#include "music_buffer.h"
#undef NDEBUG
#include <cassert>

int main() {
    using namespace std::chrono_literals;
    using namespace music_buffer;
    const auto t = Clock::time_point{} + 1h;
    Reserve r;
    // A whole batch at once: 160 ms after it, no sooner.
    assert(!r.ready(t + 159ms, t, t, 384) && r.ready(t + 160ms, t, t, 384));
    // A batch that trickles in over 150 ms keeps the same distance to the next one.
    assert(!r.ready(t + 160ms, t, t + 150ms, 384) && !r.ready(t + 309ms, t, t + 150ms, 384));
    assert(r.ready(t + 310ms, t, t + 150ms, 384));
    // Seen in the car: 170 ms of music after 161 ms, the rest of the batch right
    // behind it. Wait for the batch and the hold, or the second one comes too late.
    assert(!r.ready(t + 161ms, t, t + 155ms, 170) && !r.ready(t + 339ms, t, t + 180ms, 405));
    assert(r.ready(t + 340ms, t, t + 180ms, 405));
    // Real-time delivery starts after the hold and the longest trickle.
    assert(!r.ready(t + 399ms, t, t + 384ms, 405) && r.ready(t + 400ms, t, t + 384ms, 405));
    // Never wait without end, and never with more than a batch and the hold in hand.
    assert(!r.ready(t + 399ms, t, t + 390ms, 520) && r.ready(t + 400ms, t, t + 390ms, 520));
    assert(r.ready(t + 5ms, t, t + 5ms, 544));

    // The first underrun repeats the normal hold. Another one soon after grows it.
    r.underrun(t);
    assert(r.holdMs == 160);
    r.underrun(t + 5s);
    assert(r.holdMs == 200);
    for (int i = 2; i < 6; ++i) r.underrun(t + i*5s);
    assert(r.holdMs == 240 && !r.ready(t + 239ms, t, t, 384) && r.ready(t + 240ms, t, t, 384));
    r.steady(t + 54s);
    assert(r.holdMs == 240);
    r.steady(t + 55s);
    assert(r.holdMs == 200);
    r.steady(t + 56s);
    assert(r.holdMs == 200);
    r.steady(t + 85s);
    r.steady(t + 500s);
    assert(r.holdMs == 160);

    Gap g;
    std::vector<int16_t> block(2048, 24000);
    assert(!g.fill(block, 0xfffffc00u, 1024, 48000));
    assert(!g.fill(block, 0, 1024, 48000)); // timestamp wrap
    block.assign(2048, -24000);
    assert(g.fill(block, 2048, 1024, 48000) == 1);
    assert(block.size() == 4096 && block[0] == 23900 && block[478] == 0);
    assert(block[2047] == 0 && block[2048] == -100 && block.back() == -24000);
    block.assign(2048, 16000);
    assert(g.fill(block, 6144, 1024, 48000) == 3 && block.size() == 8192);
    block.assign(2048, 0);
    assert(!g.fill(block, 11264, 1024, 48000)); // long outage
    assert(!g.fill(block, 77, 1024, 48000)); // seek
    assert(!g.fill(block, 1102, 1024, 48000)); // fractional gap
    assert(block.size() == 2048);
    g = {};
    assert(!g.fill(block, 0, 1024, 44100));
    assert(g.fill(block, 2048, 1024, 44100) == 1 && block.size() == 2048+2*1115);
}
