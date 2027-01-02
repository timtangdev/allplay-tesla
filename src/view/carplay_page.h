// Which page the phone shows, told from the last icon of its side bar: nine
// dots on the home screen with its cards, a closed frame inside an app.
#ifndef ALLPLAY_CARPLAY_PAGE_H
#define ALLPLAY_CARPLAY_PAGE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum { PAGE_UNKNOWN, PAGE_HOME, PAGE_APP, PAGE_PLAYER } CarplayPage;

// Where to look, up from the bottom of the picture.
enum { PAGE_X = 15, PAGE_UP = 112, PAGE_SAMPLE_W = 70, PAGE_SAMPLE_H = 92 };

// A place in the picture, in shares of it. On the phone's player: inside its
// progress bar with the plain background around it.
typedef struct { double x, y, w, h; } PageBox;
static const PageBox page_bar_full = {.135, .595, .445, .12}, page_bar_narrow = {.23, .79, .64, .12};
enum { PAGE_BAR_STEP = 4, PAGE_BAR_MAX = 1 << 15 };

static int page_light(uint32_t pixel) {
    return (int)((299 * (pixel >> 16 & 255) + 587 * (pixel >> 8 & 255) + 114 * (pixel & 255)) / 1000);
}

static int page_order(const void *a, const void *b) {
    return *(const unsigned char *)a - *(const unsigned char *)b;
}

// Share of the icon in one column or row of its box.
static double page_cover(const signed char *mask, int x0, int y0, int dx, int dy, int count) {
    int set = 0;
    for (int i = 0; i < count; ++i) set += mask[(y0 + i * dy) * PAGE_SAMPLE_W + x0 + i * dx] != 0;
    return (double)set / count;
}

// Takes PAGE_SAMPLE_W x PAGE_SAMPLE_H pixels, 0xRRGGBB. The icon is lighter
// than the bar at night and darker by day, so only the contrast counts.
static CarplayPage carplay_page(const uint32_t *pixels) {
    enum { W = PAGE_SAMPLE_W, H = PAGE_SAMPLE_H, N = W * H, JOIN = 4, CONTRAST = 45 };
    unsigned char light[N], sorted[N];
    for (int i = 0; i < N; ++i)
        light[i] = (unsigned char)page_light(pixels[i]);
    memcpy(sorted, light, N);
    qsort(sorted, N, 1, page_order);
    const int ground = sorted[N / 2];
    for (int sign = 1; sign >= -1; sign -= 2) {
        signed char mask[N];
        bool seen[N];
        static int queue[N];
        for (int i = 0; i < N; ++i) {
            mask[i] = sign * (light[i] - ground) > CONTRAST;
            seen[i] = false;
        }
        for (int start = 0; start < N; ++start) {
            if (!mask[start] || seen[start]) continue;
            // Dots a few pixels apart belong to one icon.
            int head = 0, tail = 0, x0 = W, y0 = H, x1 = -1, y1 = -1;
            queue[tail++] = start;
            seen[start] = true;
            while (head < tail) {
                const int x = queue[head] % W, y = queue[head] / W;
                ++head;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
                for (int v = y - JOIN - 2; v <= y + JOIN + 2; ++v)
                    for (int u = x - JOIN - 2; u <= x + JOIN + 2; ++u)
                        if (u >= 0 && v >= 0 && u < W && v < H && mask[v * W + u] && !seen[v * W + u]) {
                            seen[v * W + u] = true;
                            queue[tail++] = v * W + u;
                        }
            }
            const int w = x1 - x0 + 1, h = y1 - y0 + 1;
            if (w < 26 || h < 22 || w > 62 || h > 62 || w > 2 * h || h > 2 * w) continue;
            if (!x0 || !y0 || x1 == W - 1 || y1 == H - 1) continue;
            // Soft edges fill narrow gaps halfway, so measure against the brightest part.
            int peak = 0;
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x)
                    if (sign * (light[y * W + x] - ground) > peak) peak = sign * (light[y * W + x] - ground);
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x)
                    mask[y * W + x] = sign * (light[y * W + x] - ground) * 100 > peak * 62;
            // Dots leave two empty columns and two empty rows, a frame none.
            double gaps[4] = {1, 1, 1, 1};
            for (int k = 0; k < 2; ++k) {
                for (int x = w * (k ? 55 : 20) / 100; x <= w * (k ? 80 : 45) / 100; ++x) {
                    const double cover = page_cover(mask, x0 + x, y0, 0, 1, h);
                    if (cover < gaps[k]) gaps[k] = cover;
                }
                for (int y = h * (k ? 55 : 20) / 100; y <= h * (k ? 80 : 45) / 100; ++y) {
                    const double cover = page_cover(mask, x0, y0 + y, 1, 0, w);
                    if (cover < gaps[2 + k]) gaps[2 + k] = cover;
                }
            }
            int empty = 0, closed = 0;
            for (int k = 0; k < 4; ++k) {
                empty += gaps[k] <= .06;
                closed += gaps[k] >= .09;
            }
            if (empty == 4) return PAGE_HOME;
            // A frame is hollow. Blurred dots are not, and must not pass for one.
            long middle = 0, count = 0;
            for (int y = y0 + h / 3; y <= y1 - h / 3; ++y)
                for (int x = x0 + w / 3; x <= x1 - w / 3; ++x, ++count)
                    middle += sign * (light[y * W + x] - ground);
            if (closed == 4 && count && middle * 100 < count * peak * 45) return PAGE_APP;
            return PAGE_UNKNOWN;
        }
    }
    return PAGE_UNKNOWN;
}

// Steps between neighbours in a row. The blurred cover behind the player has
// hardly any, a map has streets and letters.
static bool page_plain(const uint32_t *row, int columns) {
    int steps = 0;
    for (int x = 1; x < columns; ++x) steps += abs(page_light(row[x]) - page_light(row[x - 1])) > 12;
    return steps * 50 <= columns;
}

// Whether one straight bar crosses the whole strip with a plain background on
// both sides. Separators are thinner, and streets seldom run like that.
static bool carplay_player_bar(const uint32_t *strip, int columns, int rows) {
    enum { AWAY = 16, FAR = 30, CONTRAST = 14 };
    int thick = 0;
    for (int y = FAR; y < rows - FAR; ++y) {
        const uint32_t *row = strip + y * columns;
        int lighter = 0, darker = 0;
        for (int x = 0; x < columns; ++x) {
            const int here = page_light(row[x]), a = here - page_light(row[x - AWAY * columns]),
                      b = here - page_light(row[x + AWAY * columns]);
            lighter += a > CONTRAST && b > CONTRAST;
            darker += a < -CONTRAST && b < -CONTRAST;
        }
        if ((lighter > darker ? lighter : darker) * 100 >= columns * 93) {
            ++thick;
            continue;
        }
        if (thick >= 5 && thick <= 22) {
            const int middle = y - thick / 2 - 1;
            if (page_plain(strip + (middle - AWAY - 4) * columns, columns) &&
                page_plain(strip + (middle + AWAY + 4) * columns, columns)) return true;
        }
        thick = 0;
    }
    return false;
}

#endif
