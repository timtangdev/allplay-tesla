// Large lyrics over the CarPlay picture. The receiver publishes the lines and
// how the search went, this header draws them. Touches pass through to the phone.
#ifndef ALLPLAY_LYRICS_HUD_H
#define ALLPLAY_LYRICS_HUD_H

#include <cairo.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "carplay_controls.h"
#include "lyrics_settings.h"

typedef struct {
    int state; // ALLPLAY_LYRICS_*
    char song[ALLPLAY_LYRICS_LINE + 1], line[ALLPLAY_LYRICS_LINES][ALLPLAY_LYRICS_LINE + 1];
} LyricsText;

// Lines around the current one, the sizes of both and how dark the panel is.
// A smaller panel than its area stays at the bottom of it. On the phone's player
// the panel fills its area: the cover, or also the space around it.
typedef enum { LYRICS_LOW, LYRICS_COVER, LYRICS_SPREAD } LyricsFit;
typedef struct { int before, after; double size, small, shade, gap; LyricsFit fit; } LyricsStyle; // gap: between rows
enum { LYRICS_PANEL = 1, LYRICS_WORDS = 2 }; // parts to draw
#define LYRICS_ROW 1.3 // height of a row for its font size
#define LYRICS_TURN 6.283185307179586
#define LYRICS_TRAIL .3 // share of the time by which the last line starts later
enum { LYRICS_PAD = 12, LYRICS_COVER_R = 14, LYRICS_LAST = ALLPLAY_LYRICS_LINES - 1 };

static LyricsStyle lyrics_style(const AllPlayLyricsSettings *s, bool full, LyricsFit fit) {
    static const int sizes[3][2][2] = {{{40, 24}, {48, 29}}, {{40, 26}, {48, 32}}, {{56, 34}, {60, 38}}};
    const int around = (int)s->lines + 1 + full + (fit != LYRICS_LOW);
    const double size = sizes[fit][full][0] * (int)s->size / 100., small = sizes[fit][full][1] * (int)s->size / 100.;
    // Around the cover the panel has to hide the edges of it.
    const double shade = fit == LYRICS_SPREAD && s->shade < 8 ? .8 : s->shade / 10.;
    // The current line stands a little above the middle: more of what comes than of what was.
    const int ahead = around > 1 && around < ALLPLAY_LYRICS_AROUND;
    return (LyricsStyle){around - ahead, around + ahead, size, small < 24 ? 24 : small, shade, 0, fit};
}

// Free space above and below the current line, so that it stands out.
static inline double lyrics_air(const LyricsStyle *s) { return s->before + s->after ? .16 * s->size : 0; }

// Spread the lines over a panel of this height.
static inline void lyrics_fill(LyricsStyle *s, int h) {
    const double each = (h - 2 * LYRICS_PAD - LYRICS_ROW * s->size - 2 * lyrics_air(s)) / (s->before + s->after);
    if (LYRICS_ROW * s->small > each) s->small = each / LYRICS_ROW < 24 ? 24 : each / LYRICS_ROW;
    const double gap = .9 * (each - LYRICS_ROW * s->small), most = 1.3 * s->small;
    s->gap = gap < 0 ? 0 : gap > most ? most : gap;
}

static int lyrics_height(const LyricsStyle *s) {
    return (int)ceil(2 * LYRICS_PAD + LYRICS_ROW * s->size + 2 * lyrics_air(s) + (LYRICS_ROW * s->small + s->gap) * (s->before + s->after));
}

// Bytes of the character at s, 0 at the end or for invalid UTF-8.
static int lyrics_char(const char *s) {
    const unsigned char c = (unsigned char)*s;
    const int n = !c ? 0 : c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
    for (int i = 1; i < n; ++i)
        if (((unsigned char)s[i] & 0xc0) != 0x80) return 0;
    return n;
}

static inline bool lyrics_empty(const LyricsText *t) {
    return t->state == ALLPLAY_LYRICS_NONE || t->state == ALLPLAY_LYRICS_QUIET;
}

// See ALLPLAY_LYRICS_ATOM. Cairo refuses invalid UTF-8, so stop there.
static inline void lyrics_parse(LyricsText *t, const char *text, size_t length) {
    memset(t, 0, sizeof *t);
    if (length < 2 || text[0] <= '0' + ALLPLAY_LYRICS_NONE || text[0] >= '0' + ALLPLAY_LYRICS_STATES ||
        text[1] != '\n') return;
    t->state = text[0] - '0';
    size_t at = 2;
    for (int i = -1; i < ALLPLAY_LYRICS_LINES && at <= length; ++i, ++at) {
        char *out = i < 0 ? t->song : t->line[i];
        size_t used = 0;
        while (at < length && text[at] != '\n') {
            const int n = lyrics_char(text + at);
            if (!n || at + (size_t)n > length) return;
            if (used + (size_t)n <= ALLPLAY_LYRICS_LINE) {
                memcpy(out + used, text + at, (size_t)n);
                used += (size_t)n;
            }
            at += (size_t)n;
        }
    }
}

static double lyrics_width(cairo_t *c, const char *text, double size) {
    cairo_text_extents_t ext;
    cairo_set_font_size(c, size);
    cairo_text_extents(c, text, &ext);
    return ext.x_advance;
}

// A dark edge keeps white letters readable on a light map without much of a panel.
// The letters are drawn as paths, at rest as well: glyphs only stand on whole
// pixels, so a moving line would tremble and jump when it arrives.
static void lyrics_show(cairo_t *c, const char *text, double size, double x, double y, double level, double shade) {
    cairo_font_extents_t font;
    const double width = lyrics_width(c, text, size);
    cairo_font_extents(c, &font);
    cairo_move_to(c, x - width / 2, y + (font.ascent - font.descent) / 2);
    cairo_text_path(c, text);
    if (shade < .5) {
        cairo_save(c);
        cairo_set_line_join(c, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_width(c, size / 8);
        cairo_set_source_rgba(c, 0, 0, 0, (.5 - shade) * 1.4 * level);
        cairo_stroke_preserve(c);
        cairo_restore(c);
    }
    cairo_set_source_rgba(c, 1, 1, 1, level);
    cairo_fill(c);
}

// How the search went, as a small sign: dots while it runs, a note for music
// without words, and the same struck through or a struck out network if there
// is no answer.
static void lyrics_sign(cairo_t *c, int state, double x, double y, double size, double level) {
    cairo_save(c);
    cairo_translate(c, x, y);
    cairo_scale(c, size / 24, size / 24);
    cairo_push_group(c);
    cairo_set_source_rgb(c, 1, 1, 1);
    cairo_set_line_cap(c, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(c, 2.2);
    if (state == ALLPLAY_LYRICS_SEARCHING) {
        for (int i = 0; i < 3; ++i) {
            cairo_arc(c, 9 * (i - 1), 0, 2.8, 0, LYRICS_TURN);
            cairo_set_source_rgba(c, 1, 1, 1, 1 - .3 * i);
            cairo_fill(c);
        }
    } else {
        if (state == ALLPLAY_LYRICS_OFFLINE) {
            for (int i = 1; i < 3; ++i) {
                cairo_arc(c, 0, 8, 7.5 * i, -.375 * LYRICS_TURN, -.125 * LYRICS_TURN);
                cairo_stroke(c);
            }
            cairo_arc(c, 0, 7, 2.2, 0, LYRICS_TURN);
            cairo_fill(c);
        } else {
            cairo_arc(c, -3.5, 7, 3.8, 0, LYRICS_TURN);
            cairo_fill(c);
            cairo_move_to(c, -.6, 7);
            cairo_line_to(c, -.6, -9);
            cairo_curve_to(c, 1, -4.5, 6.5, -5, 5.5, 1);
            cairo_stroke(c);
        }
        if (state != ALLPLAY_LYRICS_INSTRUMENTAL) {
            cairo_move_to(c, -10, -9);
            cairo_line_to(c, 10, 11);
            cairo_set_operator(c, CAIRO_OPERATOR_CLEAR);
            cairo_set_line_width(c, 6);
            cairo_stroke_preserve(c);
            cairo_set_operator(c, CAIRO_OPERATOR_OVER);
            cairo_set_line_width(c, 2.2);
            cairo_stroke(c);
        }
    }
    cairo_pop_group_to_source(c);
    cairo_paint_with_alpha(c, level);
    cairo_restore(c);
}

// Where to cut a long line: at a space near the middle, or between two
// characters if there is none.
static size_t lyrics_cut(cairo_t *c, const char *text, double size) {
    const double half = lyrics_width(c, text, size) / 2;
    char head[ALLPLAY_LYRICS_LINE + 1];
    size_t cut = 0, space = 0;
    double best = 1e9, best_space = 1e9;
    for (size_t at = 0; text[at]; at += (size_t)lyrics_char(text + at)) {
        if (!at) continue;
        memcpy(head, text, at);
        head[at] = 0;
        const double off = fabs(lyrics_width(c, head, size) - half);
        if (off < best) { best = off; cut = at; }
        if (text[at] == ' ' && off < best_space) { best_space = off; space = at; }
    }
    return space && best_space < half * .5 ? space : cut;
}

// Without hinting, so that a line does not tremble while it moves and grows.
static void lyrics_font(cairo_t *c, bool bold) {
    cairo_font_options_t *options = cairo_font_options_create();
    cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
    cairo_set_font_options(c, options);
    cairo_font_options_destroy(options);
    cairo_select_font_face(c, "Noto Sans CJK SC", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
}

// One line where it stands: y is its middle, and a long one has two rows.
typedef struct {
    char text[2][ALLPLAY_LYRICS_LINE + 1];
    int rows; // 0 if there is no room for the line
    double size, y, level;
} LyricsRow;
typedef struct { LyricsRow line[ALLPLAY_LYRICS_LINES]; double height, step; int now; } LyricsPlan;

static inline double lyrics_share(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

// The lines to come are brighter than the ones that were sung. On a light map
// with little of a panel those would be lost, so there they stay as they are.
static void lyrics_side(cairo_t *c, LyricsRow *row, const char *text, double size, double room, double y, int away, double dim) {
    static const double levels[LYRICS_LAST] = {.78, .66, .56, .47, .4, .34, .3, .27, .25, .25};
    if (!text[0]) return;
    strcpy(row->text[0], text);
    const double width = lyrics_width(c, text, size);
    row->rows = 1;
    row->size = width > room ? size * room / width : size;
    row->y = y;
    row->level = levels[away - 1] * (1 - dim);
    if (row->level < .25) row->level = .25;
}

// The current line stays in place while the lyrics run. If it is long it
// shrinks to 70 % at most, then it takes two rows and the outer lines make
// room. Without lyrics the phone's lines pile up above the current one, and
// the panel is only as high as that.
static void lyrics_plan(cairo_t *c, const LyricsText *t, int w, int h, const LyricsStyle *s, LyricsPlan *plan) {
    const double room = w - 48, inner = h - 2 * LYRICS_PAD;
    double small = LYRICS_ROW * s->small + s->gap;
    const bool timed = t->state == ALLPLAY_LYRICS_TIMED;
    const int others = s->before + s->after, at = timed ? ALLPLAY_LYRICS_AROUND : LYRICS_LAST;
    const char *now = t->line[at];
    LyricsRow *row = &plan->line[at];
    memset(plan, 0, sizeof *plan);
    plan->now = at;
    lyrics_font(c, true);
    const double width = lyrics_width(c, now, s->size);
    const bool cut = others && width * .7 > room;
    double used = LYRICS_ROW * s->size;
    row->rows = cut ? 2 : 1;
    row->size = width > room ? s->size * room / width : s->size;
    row->level = 1;
    if (cut) {
        const size_t end = lyrics_cut(c, now, s->size);
        memcpy(row->text[0], now, end);
        strcpy(row->text[1], now + end + (now[end] == ' '));
        const double a = lyrics_width(c, row->text[0], s->size), b = lyrics_width(c, row->text[1], s->size);
        double fit = room / (a > b ? a : b);
        if (fit > .9) fit = .9;
        if (fit > inner / (2 * used)) fit = inner / (2 * used);
        row->size = s->size * fit;
        used *= 2 * fit;
    } else strcpy(row->text[0], now);
    const double big = used;
    // A line in two rows takes the free space first, then the gaps.
    double air = (inner - used - small * others) / 2;
    if (air > lyrics_air(s)) air = lyrics_air(s);
    if (air < 0) air = 0;
    if (others && s->gap > 0 && used + small * others > inner) {
        small = (inner - used) / others;
        if (small < LYRICS_ROW * s->small) small = LYRICS_ROW * s->small;
    }
    used += (timed ? 2 : 1) * air;
    int before = 0, after = 0;
    for (int i = 1; i <= at; ++i) {
        if (timed && i <= s->after && used + small <= inner + 1) { after = i; used += small; }
        if (i <= (timed ? s->before : others) && (timed || t->line[at - i][0]) &&
            used + small <= inner + 1) { before = i; used += small; }
    }
    plan->step = small;
    plan->height = timed || s->fit >= LYRICS_COVER ? h : used + 2 * LYRICS_PAD;
    const double top = h - (plan->height + used) / 2 + before * small, end = top + 2 * air + big;
    const double dim = timed ? .28 * lyrics_share(2 * s->shade - .4) : 0;
    row->y = top + air + big / 2;
    lyrics_font(c, false);
    for (int i = 1; i <= before; ++i)
        lyrics_side(c, row - i, t->line[at - i], s->small, room, top - small * (i - .5), i, dim);
    for (int i = 1; i <= after; ++i)
        lyrics_side(c, row + i, t->line[at + i], s->small, room, end + small * (i - .5), i, 0);
}

static void lyrics_row(cairo_t *c, const LyricsRow *row, bool bold, double size, double x, double y, double level, double shade) {
    lyrics_font(c, bold);
    for (int i = 0; i < row->rows && level > 0; ++i)
        lyrics_show(c, row->text[i], size, x, y + LYRICS_ROW * size * (i - (row->rows - 1) / 2.), level, shade);
}

static void lyrics_panel(cairo_t *c, int w, int h, double height, const LyricsStyle *s) {
    carplay_rounded(c, w / 2., h - height / 2, w, height, s->fit == LYRICS_COVER ? LYRICS_COVER_R : 24);
}

static inline bool lyrics_has_sign(const LyricsText *t) {
    return t->state >= ALLPLAY_LYRICS_SEARCHING && t->state < ALLPLAY_LYRICS_QUIET;
}

// With nothing to read there is a sign for how the search went.
static void lyrics_draw(cairo_t *c, const LyricsText *t, int w, int h, const LyricsStyle *s, int parts) {
    if (t->state != ALLPLAY_LYRICS_TIMED && !t->line[LYRICS_LAST][0]) {
        if (!lyrics_has_sign(t)) return;
        const double middle = s->fit >= LYRICS_COVER ? h / 2. : h - 22;
        if (parts & LYRICS_PANEL) {
            carplay_rounded(c, w / 2., middle, 68, 44, 22);
            cairo_set_source_rgba(c, .03, .04, .06, s->shade < .3 ? .3 : s->shade);
            cairo_fill(c);
        }
        if (parts & LYRICS_WORDS) lyrics_sign(c, t->state, w / 2., middle, 24, .85);
        return;
    }
    static LyricsPlan plan;
    lyrics_plan(c, t, w, h, s, &plan);
    if (parts & LYRICS_PANEL) {
        lyrics_panel(c, w, h, plan.height, s);
        cairo_set_source_rgba(c, .03, .04, .06, s->shade);
        cairo_fill(c);
    }
    if (!(parts & LYRICS_WORDS)) return;
    for (int i = 0; i < ALLPLAY_LYRICS_LINES; ++i) {
        const LyricsRow *row = &plan.line[i];
        lyrics_row(c, row, i == plan.now, row->size, w / 2., row->y, row->level, s->shade);
    }
    if (lyrics_has_sign(t)) lyrics_sign(c, t->state, w - 16, h - 14, 13, .6);
}

// Whether b is a by one line further, so that the lines can move up. After a
// seek or with another song they only fade.
static inline bool lyrics_next(const LyricsText *a, const LyricsText *b) {
    if (a->state != b->state || strcmp(a->song, b->song)) return false;
    if (b->state == ALLPLAY_LYRICS_TIMED) {
        for (int i = ALLPLAY_LYRICS_AROUND; i < LYRICS_LAST; ++i)
            if (strcmp(b->line[i], a->line[i + 1])) return false;
        return b->line[ALLPLAY_LYRICS_AROUND][0] != 0;
    }
    return a->line[LYRICS_LAST][0] && b->line[LYRICS_LAST][0] && !strcmp(b->line[LYRICS_LAST - 1], a->line[LYRICS_LAST]) &&
           !strcmp(b->line[LYRICS_LAST - 2], a->line[LYRICS_LAST - 1]);
}

// Like a spring that does not swing back: starts quickly and arrives softly. Without pow(), the viewer does not link libm.
static inline double lyrics_ease(double x) {
    x = lyrics_share(x);
    return x * x * (6 - 8 * x + 3 * x * x);
}

// A moment between two lines, time from 0 to 1. Every line goes to the place, the
// size and the brightness it has next. The upper ones go first and pull the
// others along, and the new line lights up before it has arrived.
static inline void lyrics_slide(cairo_t *c, const LyricsText *from, const LyricsText *to, int w, int h,
                                const LyricsStyle *s, double time) {
    static LyricsPlan a, b;
    lyrics_plan(c, from, w, h, s, &a);
    lyrics_plan(c, to, w, h, s, &b);
    const double height = a.height + (b.height - a.height) * lyrics_ease(time);
    int rows = 0, nth = 0;
    for (int i = 0; i <= ALLPLAY_LYRICS_LINES; ++i)
        rows += (i < ALLPLAY_LYRICS_LINES && a.line[i].rows) || (i && b.line[i - 1].rows);
    lyrics_panel(c, w, h, height, s);
    cairo_set_source_rgba(c, .03, .04, .06, s->shade);
    cairo_fill(c);
    for (int i = 0; i <= ALLPLAY_LYRICS_LINES; ++i) {
        const LyricsRow *old = i < ALLPLAY_LYRICS_LINES && a.line[i].rows ? &a.line[i] : NULL;
        const LyricsRow *new = i && b.line[i - 1].rows ? &b.line[i - 1] : NULL;
        if (!old && !new) continue;
        const double own = (time - LYRICS_TRAIL * nth++ / rows) / (1 - LYRICS_TRAIL), p = lyrics_ease(own), lit = lyrics_ease(1.5 * own);
        const double y0 = old ? old->y : new->y + b.step, y1 = new ? new->y : old->y - a.step, y = y0 + (y1 - y0) * p;
        const double l0 = old ? old->level : 0, l1 = new ? new->level : 0, level = l0 + (l1 - l0) * lit;
        const bool was = old && i == a.now, is = new && i - 1 == b.now;
        if (!old || !new || (was == is && old->rows == new->rows && !strcmp(old->text[0], new->text[0]))) {
            const LyricsRow *row = new ? new : old;
            cairo_save(c);
            if (!old || !new) { // it comes or goes at the edge of the panel
                lyrics_panel(c, w, h, height, s);
                cairo_clip(c);
            }
            lyrics_row(c, row, new ? is : was, old && new ? old->size + (new->size - old->size) * lit : row->size,
                       w / 2., y, level, s->shade);
            cairo_restore(c);
            continue;
        }
        // Bold and plain letters, or one row and two, change over. In between
        // both are there in full, or the line would flicker.
        const bool same = old->rows == new->rows;
        const double size = old->size + (new->size - old->size) * lit;
        lyrics_row(c, old, was, same ? size : old->size, w / 2., y, level * lyrics_share(same ? 2 * (1 - lit) : 1 - 1.6 * lit), s->shade);
        lyrics_row(c, new, is, same ? size : new->size, w / 2., y, level * lyrics_share(same ? 2 * lit : 1.6 * lit - .6), s->shade);
    }
    if (lyrics_has_sign(to)) lyrics_sign(c, to->state, w - 16, h - 14, 13, .6);
}

#endif
