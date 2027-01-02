#include "carplay_page.h"

#include <assert.h>
#include <stdio.h>

enum { W = PAGE_SAMPLE_W, H = PAGE_SAMPLE_H };
static uint32_t px[W * H];

static uint32_t mix(uint32_t a, uint32_t b, int part) {
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8)
        out |= (((a >> s & 255) * (uint32_t)(100 - part) + (b >> s & 255) * (uint32_t)part) / 100) << s;
    return out;
}
static void bar(uint32_t top, uint32_t bottom) {
    for (int i = 0; i < W * H; ++i) px[i] = mix(top, bottom, i / W * 100 / H);
}
static void box(int x, int y, int w, int h, uint32_t color) {
    for (int v = y; v < y + h; ++v)
        for (int u = x; u < x + w; ++u) px[v * W + u] = color;
}
static void blur(void) { // compressed video has soft edges
    static uint32_t from[W * H];
    memcpy(from, px, sizeof px);
    for (int y = 1; y < H - 1; ++y)
        for (int x = 1; x < W - 1; ++x) {
            uint32_t out = 0;
            for (int s = 0; s < 24; s += 8) {
                unsigned sum = 0;
                for (int v = -1; v <= 1; ++v)
                    for (int u = -1; u <= 1; ++u) sum += from[(y + v) * W + x + u] >> s & 255;
                out |= (uint32_t)(sum / 9) << s;
            }
            px[y * W + x] = out;
        }
}
static void grid(int x, int y, int cell, int gap, uint32_t color) {
    for (int i = 0; i < 9; ++i) box(x + i % 3 * (cell + gap), y + i / 3 * (cell + gap), cell, cell, color);
}
static void frame(int x, int y, int w, int h, int line, uint32_t color, uint32_t ground) {
    box(x, y, w, h, color);
    box(x + line, y + line, w - 2 * line, h - 2 * line, ground);
}

// The strip with the player's progress bar: partly played, with its knob.
enum { BW = 214, BH = 124 };
static uint32_t strip[BW * BH];
static void stripe(int y, int thick, int from, int to, uint32_t color) {
    for (int v = y; v < y + thick; ++v)
        for (int x = from; x < to; ++x) strip[v * BW + x] = color;
}
static void blurred_cover(uint32_t a, uint32_t b) {
    for (int i = 0; i < BW * BH; ++i) strip[i] = mix(a, b, (i % BW + i / BW) * 100 / (BW + BH));
}
static void player(void) {
    const uint32_t grounds[][2] = {{0x604838, 0x30384a}, {0x5a8a98, 0x8878a0}, {0x101014, 0x181820}, {0xd8dce4, 0xc0c8d8}};
    for (size_t i = 0; i < sizeof grounds / sizeof *grounds; ++i) {
        const bool day = i == 3;
        const uint32_t played = day ? 0x202024 : 0xffffff, rest = day ? 0x808890 : 0xb0a8a0;
        for (int y = 40; y <= 70; y += 15) {
            blurred_cover(grounds[i][0], grounds[i][1]);
            assert(!carplay_player_bar(strip, BW, BH));
            stripe(y, 14, 0, 90, played);
            stripe(y, 14, 90, BW, rest);
            stripe(y - 7, 28, 86, 95, played);
            assert(carplay_player_bar(strip, BW, BH));
            blurred_cover(grounds[i][0], grounds[i][1]);
            stripe(y, 14, 0, 150, played); // ends too early
            assert(!carplay_player_bar(strip, BW, BH));
            blurred_cover(grounds[i][0], grounds[i][1]);
            stripe(y, 2, 0, BW, played); // a separator
            assert(!carplay_player_bar(strip, BW, BH));
            blurred_cover(grounds[i][0], grounds[i][1]);
            stripe(y - 20, 50, 0, BW, played); // a row of a list
            assert(!carplay_player_bar(strip, BW, BH));
        }
    }
    blurred_cover(0x141c2c, 0x141c2c); // a straight street that others cross
    for (int x = 20; x < BW; x += 30) stripe(0, BH, x, x + 4, 0x708090);
    stripe(55, 14, 0, BW, 0x8090a0);
    assert(!carplay_player_bar(strip, BW, BH));
}

int main(void) {
    player();
    const struct { uint32_t top, bottom, icon; } themes[] = {
        {0x4a3a80, 0x302850, 0xf0f0f4}, {0x0878a8, 0x5088c0, 0xf0f8ff}, // night
        {0xd8dce4, 0xe8eaf0, 0x303034}, {0x101012, 0x181820, 0xffffff}};
    for (size_t t = 0; t < sizeof themes / sizeof *themes; ++t) {
        for (int shift = -8; shift <= 8; shift += 8) {
            bar(themes[t].top, themes[t].bottom);
            assert(carplay_page(px) == PAGE_UNKNOWN);
            grid(14 + shift / 2, 26 + shift, 11, 5, themes[t].icon);
            blur();
            assert(carplay_page(px) == PAGE_HOME);
            bar(themes[t].top, themes[t].bottom);
            frame(14 + shift / 2, 26 + shift, 44, 36, 5, themes[t].icon, mix(themes[t].top, themes[t].bottom, 50));
            blur();
            assert(carplay_page(px) == PAGE_APP);
            // The same with a line down the middle of the frame.
            box(34 + shift / 2, 26 + shift, 4, 36, themes[t].icon);
            assert(carplay_page(px) == PAGE_APP);
            bar(themes[t].top, themes[t].bottom);
            box(14, 26, 44, 44, themes[t].icon); // some app's icon
            assert(carplay_page(px) == PAGE_UNKNOWN);
        }
    }
    puts("carplay page ok");
    return 0;
}
