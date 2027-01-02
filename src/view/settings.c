#define _GNU_SOURCE
#include "settings.h"
#define CARPLAY_CONTROLS_CAIRO
#include "carplay_controls.h"
#include "lyrics_layout.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

// Backend hooks. carplay-view runs as tesla; a datagram only asks the
// root-owned allplay-rootd (started by restart_media.sh) to perform the
// privileged settings changes. Sending is deliberately
// non-blocking and best-effort so a missing daemon cannot stall the viewer.
static bool ask_allplay_rootd(const char *what, const char *arg) {
    const char *path = getenv("ALLPLAY_ROOTD_SOCK");
    if (!path || !*path) path = "/run/allplay-rootd.sock";
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof a.sun_path) {
        close(fd);
        return false;
    }
    strcpy(a.sun_path, path);
    char line[64];
    int n = snprintf(line, sizeof line, "%s %s\n", what, arg);
    bool sent = n > 0 && (size_t)n < sizeof line &&
                sendto(fd, line, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT,
                       (struct sockaddr *)&a, sizeof a) == n;
    if (!sent && getenv("ALLPLAY_SETTINGS_DEBUG"))
        perror("allplay settings request");
    close(fd);
    return sent;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void settings_clear_hotspot_info(AllPlaySettings *s) {
    // A deadline denotes a live socket, including fd 0 in a detached view.
    if (s->hotspot_info.deadline) close(s->hotspot_info.fd);
    explicit_bzero(&s->hotspot_info, sizeof s->hotspot_info);
}

static int request_hotspot_info(void) {
    const char *path = getenv("ALLPLAY_ROOTD_SIM_INFO");
    if (!path || !*path) path = HOTSPOT_INFO_PATH;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (*path != '/' || strlen(path) >= sizeof addr.sun_path) return -1;
    strcpy(addr.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct ucred peer;
    socklen_t size = sizeof peer;
    uid_t owner = !strcmp(path, HOTSPOT_INFO_PATH) ? 0 : geteuid();
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) ||
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) ||
        size != sizeof peer || peer.uid != owner) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool valid_hotspot_text(const char *text, size_t capacity) {
    // Reject invalid UTF-8, control characters and directional overrides.
    // Ignore edge spaces only for validation. Render the original verbatim.
    if (!memchr(text, 0, capacity)) return false;
    text += strspn(text, " ");
    size_t n = strlen(text);
    while (n && text[n-1] == ' ') --n;
    char clean[sizeof ((HotspotInfo *)0)->password];
    bool valid = device_copy_name(clean, sizeof clean, text) && strlen(clean) == n &&
                 !memcmp(clean, text, n);
    explicit_bzero(clean, sizeof clean);
    return valid;
}

// One private packet per request. Poll alongside the regular 250 ms state
// refresh so the settings page never waits for rootd or the radio service.
static bool refresh_hotspot_info(AllPlaySettings *s, long long now) {
    bool visible = s->hotspot_info.value.ssid[0] != 0;
    if (!s->open || s->search.phones.adapter[0] || s->confirm_id[0] ||
        s->sim_share.state <= 0 || s->sim_share.wait_until || !s->hotspot.on ||
        s->hotspot.pending || s->hotspot.unknown || s->hotspot.wait_until ||
        s->radios.wifi != WIFI_READY || !hotspot_valid(&s->network)) {
        settings_clear_hotspot_info(s);
        return visible;
    }
    if (!s->hotspot_info.deadline) {
        if (now < s->hotspot_info.next_request) return false;
        int fd = request_hotspot_info();
        if (fd >= 0) {
            s->hotspot_info.fd = fd;
            s->hotspot_info.deadline = now + 3000;
            return false;
        }
    } else if (now < s->hotspot_info.deadline) {
        HotspotInfo next;
        ssize_t n = recv(s->hotspot_info.fd, &next, sizeof next, MSG_TRUNC | MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return false;
        bool valid = n == sizeof next && valid_hotspot_text(next.ssid, sizeof next.ssid) &&
                     valid_hotspot_text(next.password, sizeof next.password);
        if (valid) {
            bool changed = memcmp(&s->hotspot_info.value, &next, sizeof next) != 0;
            settings_clear_hotspot_info(s);
            s->hotspot_info.value = next;
            s->hotspot_info.next_request = now + 5000;
            explicit_bzero(&next, sizeof next);
            return changed;
        }
        explicit_bzero(&next, sizeof next);
    }
    settings_clear_hotspot_info(s);
    s->hotspot_info.next_request = now + 3000;
    return visible;
}

static void toggle(SettingsSwitch *s, const char *name) {
    s->on = !s->on;
    if (!s->on) s->starting = false;
    // Keep the standalone viewer usable without a settings backend. For a
    // delivered request, allow rootd a short time to publish its pending bit.
    s->wait_until = ask_allplay_rootd(name, s->on ? "on" : "off") ? now_ms() + 1000 : 0;
}

static bool sync_switch(SettingsSwitch *s, int actual, unsigned mask, unsigned bit, long long now) {
    bool pending = mask & bit;
    // The other switch may still be occupying rootd's serial command loop.
    if (!pending && s->wait_until && actual != s->on && (mask || now < s->wait_until))
        return false;
    // Bluetooth recovery reports off while it re-registers the controller.
    // Preserve a known on position until recovery finishes or the user cancels.
    bool keep = pending && (s->wait_until || s->pending || (bit == 1 && s->on));
    bool on = (keep || actual < 0) ? s->on : actual != 0;
    // A viewer opened during startup shows the reported off position. Keep
    // the startup label across polls unless the user requests off.
    bool starting = bit == 1 && pending && actual == 0 && (!keep || s->on || s->starting);
    bool changed = s->wait_until || on != s->on || pending != s->pending || (actual < 0) != s->unknown ||
                   starting != s->starting;
    *s = (SettingsSwitch){.on = on, .pending = pending, .unknown = actual < 0, .starting = starting};
    return changed;
}

// Never show an optimistic change. In particular, a transition from waiting
// for the hotspot to active does not acknowledge a pending request to stop.
static bool sync_confirmed(ConfirmedSwitch *s, int state, long long now) {
    bool changed = s->state != state;
    if (changed && (s->state <= 0 || state <= 0)) {
        s->wait_until = 0;
        s->error = NULL;
    }
    s->state = state;
    if (s->wait_until && now >= s->wait_until) {
        s->wait_until = 0;
        s->error = "确认超时，请重试";
        changed = true;
    }
    return changed;
}

static bool refresh_switches(AllPlaySettings *s, long long now) {
    // Each snapshot is atomically replaced in /run. Reopen it to follow
    // restarts and changes made outside the settings page.
    RootdState next = {.radios.hci = HCI_UNKNOWN};
    bool available = rootd_state_read(getenv("ALLPLAY_ROOTD_STATE"), &next);
    // The endpoint can change without a switch or readiness transition.
    Hotspot network = {0};
    if (next.radios.wifi == WIFI_READY) {
        const char *path = getenv("ALLPLAY_ROOTD_HOTSPOT");
        if (!hotspot_read(path && *path ? path : HOTSPOT_PATH, &network)) network = (Hotspot){0};
    }
    bool new_network = !hotspot_equal(&s->network, &network);
    if (new_network) settings_clear_hotspot_info(s);
    bool changed = s->radios.hci != next.radios.hci || s->radios.role != next.radios.role ||
                   s->radios.wifi != next.radios.wifi || s->mfi_missing != next.mfi_missing || new_network;
    s->mfi_missing = next.mfi_missing;
    s->radios = next.radios;
    s->network = network;
    if (sync_confirmed(&s->va_block, available ? next.va_block : -1, now)) changed = true;
    if (sync_confirmed(&s->sim_share, available ? next.sim_share : SIM_SHARE_UNAVAILABLE, now))
        changed = true;
    if (available) {
        if (sync_switch(&s->bluetooth, next.bluetooth, next.pending, 1, now)) changed = true;
        if (sync_switch(&s->hotspot, next.hotspot, next.pending, 2, now)) changed = true;
    }
    if (refresh_hotspot_info(s, now)) changed = true;
    return changed;
}

enum {
    PAGE_W = 1180, MARGIN = 64, BACK_X = 86, BACK_Y = 66,
    HEADER_H = BACK_Y + 48,
    TAB_Y = HEADER_H + 44, TAB_W = 246, TAB_H = 52, TAB_GAP = 16,
    TAB_X = MARGIN + TAB_W/2, TABS = 4,
    CONTENT_TOP = TAB_Y + TAB_H/2 + 12,
    CONTENT_SHIFT = 76, VEHICLE_TOP = CONTENT_TOP + 58,
    SWITCH_X = PAGE_W - 150,
    FIRST_Y = 246, ROW_H = 114, DEVICES_Y = 468, LIST_Y = 518,
    DEVICE_ROW_H = 88, ADVANCED_HEADER_H = 64, ADVANCED_ROW_H = 80,
    HOTSPOT_INFO_H = 64, SAMPLE_H = 325,
    DELAY_STEP = 90, DELAY_X = SWITCH_X - DELAY_STEP,
    BOTTOM_PAD = 14,
    PAGE_H = LIST_Y + SETTINGS_ROWS * DEVICE_ROW_H + ADVANCED_HEADER_H + ADVANCED_ROW_H + BOTTOM_PAD,
    SEARCH_W = 200, SEARCH_X = PAGE_W - MARGIN - SEARCH_W/2,
    NEXT_X = SEARCH_X - SEARCH_W/2 - 64, PREVIOUS_X = NEXT_X - 176,
    CONNECT_X = 800, FORGET_X = 1000, KEEP_X = 420, CONFIRM_X = 760, CONFIRM_Y = PAGE_H/2 + 100,
    GEAR_SIZE = 88, GEAR_MARGIN = 24, RAIL_W = 80, RAIL_STEP = 88,
    STRIP_H = 80, STRIP_STEP = 172,
    SEGMENT_W = 100, SEGMENTS = 3, SEGMENTS_X = SWITCH_X + 48 - SEGMENTS * SEGMENT_W
};
static const double tau = 6.283185307179586;

static double page_scale(int w, int h) {
    double scale = w < PAGE_W ? (double)w / PAGE_W : 1;
    return h < PAGE_H * scale ? (double)h / PAGE_H : scale;
}

static bool searching(const AllPlaySettings *s) {
    return s->search.phones.adapter[0] != 0;
}

static const PairedDevices *visible_devices(const AllPlaySettings *s) {
    return searching(s) ? &s->search.phones : &s->devices;
}

static size_t pages(const AllPlaySettings *s) {
    return (visible_devices(s)->count + SETTINGS_ROWS - 1) / SETTINGS_ROWS;
}

static int device_rows(const AllPlaySettings *s) {
    size_t count = visible_devices(s)->count;
    size_t first = s->page * SETTINGS_ROWS;
    // Leave room for the illustration and instructions in an empty list.
    if (count <= first || count - first >= SETTINGS_ROWS) return SETTINGS_ROWS;
    return (int)(count - first);
}

static int hotspot_info_height(const AllPlaySettings *s) {
    return s->hotspot_info.value.ssid[0] ? HOTSPOT_INFO_H : 0;
}

// Window layout has its own tab with a fixed four-row group.
#define WINDOW_TOP VEHICLE_TOP
#define WINDOW_ROWS 5

// The music and vehicle tabs are lists of rows in groups with a title.
enum { TAB_MUSIC = 2, TAB_VEHICLE };
enum {
    ROW_CARD, ROW_LYRICS, ROW_DELAY, ROW_SAMPLE, ROW_LINES, ROW_SIZE, ROW_SHADE,
    ROW_SPEED, ROW_PLACE, ROW_VA, ROW_SIM, ROW_GEOFENCE, ROW_STATS, ROWS
};
typedef struct { const char *title; int tab, first, end; } RowGroup;
static const RowGroup groups[] = {
    {"媒体卡片", TAB_MUSIC, ROW_CARD, ROW_LYRICS}, {"歌词", TAB_MUSIC, ROW_LYRICS, ROW_SAMPLE},
    {"歌词外观", TAB_MUSIC, ROW_SAMPLE, ROW_SPEED},
    {"车速", TAB_VEHICLE, ROW_SPEED, ROW_VA}, {"车辆功能", TAB_VEHICLE, ROW_VA, ROWS},
};
enum { GROUPS = sizeof groups / sizeof *groups };

static int row_height(const AllPlaySettings *s, int row) {
    if (row == ROW_SAMPLE) return SAMPLE_H;
    return ADVANCED_ROW_H + (row == ROW_SIM ? hotspot_info_height(s) : 0);
}

static int group_height(const AllPlaySettings *s, const RowGroup *g) {
    int h = 0;
    for (int row = g->first; row < g->end; ++row) h += row_height(s, row);
    return h;
}

// Top of a group, or the bottom of the tab for GROUPS.
static int group_top(const AllPlaySettings *s, int group) {
    int y = VEHICLE_TOP;
    for (int i = 0; i < group; ++i)
        if (groups[i].tab == s->tab) y += group_height(s, &groups[i]) + ADVANCED_HEADER_H;
    return group == GROUPS ? y - ADVANCED_HEADER_H : y;
}

// The original settings page defines the initial scale and top inset.
// Each tab extends below it without shrinking controls on a short display.
static int scroll_limit(const AllPlaySettings *s, int w, int h) {
    if (!s->open || searching(s)) return 0;
    double scale = page_scale(w, h);
    int bottom = s->tab == 0
        ? LIST_Y + device_rows(s) * DEVICE_ROW_H + CONTENT_SHIFT + BOTTOM_PAD
        : s->tab == 1
        ? WINDOW_TOP + WINDOW_ROWS * ADVANCED_ROW_H + BOTTOM_PAD
        : group_top(s, GROUPS) + BOTTOM_PAD;
    double overflow = (h - PAGE_H * scale) / 2 + bottom * scale - h;
    return overflow > 0 ? (int)(overflow + .5) : 0;
}

bool settings_scroll(AllPlaySettings *s, int w, int h, int delta_pixels) {
    if (s->confirm_id[0] && delta_pixels) return false;
    int limit = scroll_limit(s, w, h);
    long long target = (long long)s->scroll_y + delta_pixels;
    int offset = target < 0 ? 0 : target > limit ? limit : (int)target;
    if (offset == s->scroll_y) return false;
    s->scroll_y = offset;
    return true;
}

static bool can_discover(const AllPlaySettings *s) {
    if (!s->bluetooth.on || s->bluetooth.pending || s->bluetooth.unknown ||
        s->bluetooth.wait_until || s->radios.hci < 0 || !s->devices_available ||
        (s->radios.role != ADAPTER_FRONT && s->radios.role != ADAPTER_REAR)) return false;
    // Either selected controller can discover phones while idle, even with Wi-Fi off.
    for (size_t i = 0; i < s->devices.count; ++i)
        if (s->devices.items[i].flags & (DEVICE_ACTIVE | DEVICE_CONNECTING | DEVICE_REMOVING))
            return false;
    return true;
}

static bool can_pair(const AllPlaySettings *s, const PairedDevice *d) {
    if (!s->search.phones.ready || s->search.requested[0] || d->flags) return false;
    for (size_t i = 0; i < s->devices.count; ++i)
        if (!strcmp(d->id, s->devices.items[i].id)) return false;
    return true;
}

static bool can_connect(const AllPlaySettings *s, const PairedDevice *d) {
    return s->bluetooth.on && !s->bluetooth.pending && !s->bluetooth.unknown &&
           s->hotspot.on && !s->hotspot.pending && !s->hotspot.unknown &&
           s->devices.ready && (d->flags & DEVICE_IAP) &&
           !(d->flags & (DEVICE_ACTIVE | DEVICE_BLOCKED | DEVICE_CONNECTING | DEVICE_REMOVING));
}

static bool can_forget(const PairedDevice *d) {
    return !(d->flags & (DEVICE_ACTIVE | DEVICE_REMOVING));
}

// A confirmation belongs to a Bluetooth identity, never a display name or row.
static const PairedDevice *confirmation(const AllPlaySettings *s) {
    if (!s->confirm_id[0]) return NULL;
    for (size_t i = 0; i < s->devices.count; ++i) {
        const PairedDevice *d = &s->devices.items[i];
        if (!strcmp(d->id, s->confirm_id) && can_forget(d)) return d;
    }
    return NULL;
}

static bool same_devices(const PairedDevices *a, const PairedDevices *b) {
    if (a->ready != b->ready || a->count != b->count || strcmp(a->adapter, b->adapter)) return false;
    for (size_t i = 0; i < a->count; ++i) {
        const PairedDevice *x = &a->items[i], *y = &b->items[i];
        if (x->flags != y->flags || strcmp(x->id, y->id) || strcmp(x->name, y->name))
            return false;
    }
    return true;
}

static void end_search(AllPlaySettings *s, bool cancel) {
    if (!searching(s)) return;
    if (cancel) ask_allplay_rootd("cancel", s->search.phones.adapter);
    s->page = s->search.previous_page;
    memset(&s->search, 0, sizeof s->search);
    s->notice = NULL;
    if (s->page >= pages(s)) s->page = pages(s) ? pages(s) - 1 : 0;
}

static bool refresh_search(AllPlaySettings *s, long long now) {
    if (!searching(s)) return false;
    PairedDevices *phones = &s->search.phones;
    if (!can_discover(s) || s->search.hci != s->radios.hci ||
        strcmp(phones->adapter, s->devices.adapter)) {
        end_search(s, true);
        return true;
    }
    const char *path = getenv("ALLPLAY_ROOTD_PAIRING");
    PairedDevices next;
    if (!devices_read(path && *path ? path : PAIRING_PATH, &next) ||
        strcmp(next.adapter, phones->adapter)) {
        // The first publication may lag the request. Once seen, withdrawal
        // ends this search, including success and timeout.
        if (now < s->search.wait_until) return false;
        bool starting = s->search.wait_until != 0;
        end_search(s, starting);
        if (starting) {
            s->notice = "未能开始搜索，请重试";
            s->notice_until = now + 3500;
        }
        return true;
    }
    if (!s->search.wait_until && same_devices(phones, &next)) return false;
    s->search.wait_until = 0;
    *phones = next;
    return true;
}

bool settings_refresh(AllPlaySettings *s) {
    long long now = now_ms();
    if (now < s->next_refresh) return false;
    s->next_refresh = now + 250;
    bool changed = refresh_switches(s, now);
    const char *path = getenv("ALLPLAY_ROOTD_DEVICES");
    PairedDevices next = {0};
    bool available = devices_read(path && *path ? path : DEVICES_PATH, &next);
    if (!available) next = (PairedDevices){0};
    if (available != s->devices_available || !same_devices(&s->devices, &next)) {
        // The same phone may have independent bonds on two controllers.
        if (strcmp(s->devices.adapter, next.adapter)) s->confirm_id[0] = 0;
        s->devices_available = available;
        s->devices = next;
        if (!confirmation(s)) s->confirm_id[0] = 0;
        s->notice = NULL;
        changed = true;
    }
    if (refresh_search(s, now)) changed = true;
    if (s->page >= pages(s)) s->page = pages(s) ? pages(s) - 1 : 0;
    if (s->notice && now >= s->notice_until) {
        s->notice = NULL;
        changed = true;
    }
    return changed;
}

static bool phone_request(const AllPlaySettings *s, const PairedDevice *d, const char *command) {
    char target[sizeof s->devices.adapter + sizeof d->id];
    snprintf(target, sizeof target, "%s %s", s->devices.adapter, d->id);
    return ask_allplay_rootd(command, target);
}

static void device_request(AllPlaySettings *s, const PairedDevice *d, bool forget) {
    bool sent = phone_request(s, d, forget ? "forget" : "connect");
    s->notice = !sent ? "请求发送失败，请稍后重试" :
                forget ? "已发送取消配对请求" : "已发送连接请求";
    s->notice_until = now_ms() + 3500;
}

// Placement, painting and touch use the same local coordinates. The native
// phone image stays intact even when the controls sit on the left dock.
// The buttons next to the CarPlay picture, in order.
enum { BAR_WIDTH, BAR_LYRICS, BAR_GEAR, BAR_MAX };
static int bar_items(const AllPlaySettings *s, int position, int items[BAR_MAX]) {
    int n = 0;
    if (s->layout_flags & ALLPLAY_CONTROLS) items[n++] = BAR_WIDTH;
    // The waiting / first-pair page always keeps the original toolbar.
    if (position == SETTINGS_RAIL && !s->status_page && s->lyrics.enabled) items[n++] = BAR_LYRICS;
    if (s->status_page || s->status_settings) items[n++] = BAR_GEAR;
    return n;
}

// The dots on the button: 1 or 2, or 0 for hidden.
static unsigned lyrics_place_for_bar(const AllPlaySettings *s) {
    if (s->on_player) return s->lyrics.player == ALLPLAY_LYRICS_NOT_PLAYER ? 0 : s->lyrics.player + 1;
    return s->layout_flags & ALLPLAY_WIDE ? s->lyrics.full : s->lyrics.narrow;
}

int settings_lyrics_result(const AllPlaySettings *s) {
    return s->lyrics_state == ALLPLAY_LYRICS_SEARCHING ? 1 : s->lyrics_state > ALLPLAY_LYRICS_SEARCHING ? 2 : 0;
}

void settings_place(AllPlaySettings *s, bool native, int w, int h,
                    int video_x, int video_y, int video_h) {
    // Layout restoration and video timing are only available in native QtCar.
    s->native = native;
    // Resizing and list changes can both shorten the visible page.
    settings_scroll(s, w, h, 0);
    if (!native) {
        s->bar = (SettingsBar){w - GEAR_MARGIN - GEAR_SIZE, h - GEAR_MARGIN - GEAR_SIZE,
                               GEAR_SIZE, GEAR_SIZE, SETTINGS_CORNER, GEAR_SIZE};
        return;
    }
    int below = h - video_y - video_h;
    const bool strip = below >= STRIP_H + 16;
    int items[BAR_MAX], count = bar_items(s, strip ? SETTINGS_BELOW : SETTINGS_RAIL, items);
    if (!count) count = 1; // an empty toolbar still needs a size
    if (strip) {
        // The 1180x1020 right window has 178 spare rows below a 16:9 image.
        s->bar = (SettingsBar){(w - count * STRIP_STEP) / 2, h - (below + STRIP_H) / 2,
                               count * STRIP_STEP, STRIP_H, SETTINGS_BELOW, STRIP_STEP};
    } else {
        // At 1920x1080 the gap between the last recent app and Home is
        // y=694..1005 on the left dock. Prefer a side margin when available.
        int cx = video_x >= RAIL_W + 16 ? video_x / 2 : video_x + (58 * video_h + 540) / 1080;
        // Three buttons just fit in, and closer together in the narrow view.
        const int step = count == BAR_MAX && video_h < 1030 ? RAIL_STEP - 8 : RAIL_STEP;
        int cy = video_y + ((count == BAR_MAX ? 849 : 840) * video_h + 540) / 1080;
        int x = cx - RAIL_W / 2, y = cy - count * step / 2;
        s->bar = (SettingsBar){x < 0 ? 0 : x, y < 0 ? 0 : y,
                               RAIL_W, count * step, SETTINGS_RAIL, step};
    }
}

static SettingsAction width_action(unsigned flags) {
    if (flags & ALLPLAY_WIDE) return SETTINGS_SHRINK;
    return flags & ALLPLAY_CAN_EXPAND ? SETTINGS_EXPAND : SETTINGS_DISABLED;
}

static SettingsAction confirmed_action(const AllPlaySettings *s, bool sim) {
    const ConfirmedSwitch *control = sim ? &s->sim_share : &s->va_block;
    if (control->state < 0 || control->wait_until) return SETTINGS_DISABLED;
    // A change between press and release invalidates the original gesture.
    if (sim) return control->state ? SETTINGS_SIM_SHARE_OFF : SETTINGS_SIM_SHARE_ON;
    return control->state ? SETTINGS_VA_BLOCK_OFF : SETTINGS_VA_BLOCK_ON;
}

// Left and right of the value between the minus and plus buttons.
static int delay_side(double x) {
    x -= DELAY_X;
    if (x >= -3*DELAY_STEP/2 && x < -DELAY_STEP/2) return -1;
    return x >= DELAY_STEP/2 && x < 3*DELAY_STEP/2;
}

static SettingsAction row_action(const AllPlaySettings *s, double x, double y) {
    int row = ROWS;
    for (int i = 0; i < GROUPS && row == ROWS; ++i) {
        const int top = group_top(s, i);
        if (groups[i].tab != s->tab || y < top || y >= top + group_height(s, &groups[i])) continue;
        y -= top;
        for (row = groups[i].first; y >= row_height(s, row); ++row) y -= row_height(s, row);
    }
    if (row == ROWS) return SETTINGS_NONE;
    const int segment = x < SEGMENTS_X ? -1 : (int)(x - SEGMENTS_X) / SEGMENT_W;
    const bool chosen = segment >= 0 && segment < SEGMENTS;
    const int side = delay_side(x);
    switch (row) {
    case ROW_SPEED: return chosen ? SETTINGS_SPEED_MODE + segment : SETTINGS_DISABLED;
    case ROW_PLACE: return chosen ? SETTINGS_SPEED_PLACE + segment : SETTINGS_DISABLED;
    case ROW_CARD: return SETTINGS_MEDIA_CARD;
    case ROW_LYRICS: return SETTINGS_LYRICS;
    case ROW_LINES: return chosen ? SETTINGS_LYRICS_LINES + segment : SETTINGS_DISABLED;
    case ROW_SIZE:
        if (side < 0 && s->lyrics.size > ALLPLAY_LYRICS_MIN_SIZE) return SETTINGS_LYRICS_SMALLER;
        if (side > 0 && s->lyrics.size < ALLPLAY_LYRICS_MAX_SIZE) return SETTINGS_LYRICS_LARGER;
        return SETTINGS_DISABLED;
    case ROW_SHADE:
        if (side < 0 && s->lyrics.shade > 0) return SETTINGS_LYRICS_LIGHTER;
        if (side > 0 && s->lyrics.shade < ALLPLAY_LYRICS_MAX_SHADE) return SETTINGS_LYRICS_DARKER;
        return SETTINGS_DISABLED;
    case ROW_DELAY:
        if (side < 0 && s->lyrics.delay > -ALLPLAY_LYRICS_MAX_DELAY) return SETTINGS_LYRICS_EARLIER;
        if (side > 0 && s->lyrics.delay < ALLPLAY_LYRICS_MAX_DELAY) return SETTINGS_LYRICS_LATER;
        return SETTINGS_DISABLED;
    case ROW_VA: return confirmed_action(s, false);
    case ROW_SIM: return y < ADVANCED_ROW_H ? confirmed_action(s, true) : SETTINGS_DISABLED;
    case ROW_GEOFENCE: return SETTINGS_GEOFENCE;
    case ROW_STATS: return SETTINGS_STATS;
    default: return SETTINGS_DISABLED;
    }
}

static SettingsAction window_action(const AllPlaySettings *s, double x, double y) {
    if (!s->native || s->tab != 1) return SETTINGS_NONE;
    y -= WINDOW_TOP;
    if (y < 0 || y >= WINDOW_ROWS * ADVANCED_ROW_H) return SETTINGS_NONE;
    if (y < ADVANCED_ROW_H) return SETTINGS_STATUS_SETTINGS;
    y -= ADVANCED_ROW_H;
    if (y < ADVANCED_ROW_H) return SETTINGS_STATUS_TEXT;
    y -= ADVANCED_ROW_H;
    if (y < ADVANCED_ROW_H) return SETTINGS_FIXED_SIZE;
    y -= ADVANCED_ROW_H;
    if (y < ADVANCED_ROW_H) return SETTINGS_AUTO_RESTORE;
    y -= ADVANCED_ROW_H;
    const int side = delay_side(x);
    if (side < 0 && s->restore_seconds > ALLPLAY_RESTORE_MIN_SECONDS) return SETTINGS_DELAY_DECREASE;
    if (side > 0 && s->restore_seconds < ALLPLAY_RESTORE_MAX_SECONDS) return SETTINGS_DELAY_INCREASE;
    return SETTINGS_DISABLED;
}

SettingsAction settings_hit(const AllPlaySettings *s, int w, int h, long x, long y) {
    if (!s->open) {
        const SettingsBar *bar = &s->bar;
        x -= bar->x;
        y -= bar->y;
        if (x < 0 || y < 0 || x >= bar->w || y >= bar->h) return SETTINGS_NONE;
        if (bar->position == SETTINGS_CORNER) {
            const int r = GEAR_SIZE / 2;
            return (x-r)*(x-r) + (y-r)*(y-r) <= r*r ? SETTINGS_OPEN : SETTINGS_NONE;
        }
        int items[BAR_MAX];
        const int count = bar_items(s, bar->position, items);
        const int at = (int)(bar->position == SETTINGS_RAIL ? y : x), index = at / bar->step;
        if (index >= count) return SETTINGS_NONE;
        const int inside = at % bar->step;
        if ((index && inside < 4) || (index + 1 < count && inside >= bar->step - 4)) return SETTINGS_DISABLED;
        return items[index] == BAR_WIDTH ? width_action(s->layout_flags) :
               items[index] == BAR_LYRICS ? SETTINGS_LYRICS_BUTTON : SETTINGS_OPEN;
    }
    double scale = page_scale(w, h);
    double px = (x - w / 2.) / scale + PAGE_W / 2.;
    double py = (y - h / 2.) / scale + PAGE_H / 2.;
    if (s->confirm_id[0]) {
        if (py >= CONFIRM_Y-40 && py < CONFIRM_Y+40) {
            if (px >= KEEP_X-153 && px < KEEP_X+153) return SETTINGS_KEEP;
            if (px >= CONFIRM_X-153 && px < CONFIRM_X+153) return SETTINGS_CONFIRM;
        }
        return SETTINGS_DISABLED;
    }
    if (py >= BACK_Y-48 && py < HEADER_H) {
        if (px >= BACK_X-48 && px < BACK_X+48)
            return searching(s) ? SETTINGS_CANCEL_SEARCH : SETTINGS_BACK;
    }
    if (py >= TAB_Y - TAB_H/2 && py < TAB_Y + TAB_H/2) {
        for (int i = 0; i < TABS; ++i) {
            double x = MARGIN + i * (TAB_W + TAB_GAP);
            if (px >= x && px < x + TAB_W) return SETTINGS_TAB_CARPLAY + i;
        }
    }
    if (py < HEADER_H || px < MARGIN || px >= PAGE_W - MARGIN) return SETTINGS_NONE;
    py += s->scroll_y / scale;
    if (s->tab >= TAB_MUSIC) return row_action(s, px, py);
    if (s->tab == 1) return window_action(s, px, py);
    py -= CONTENT_SHIFT;
    if (py >= FIRST_Y - ROW_H/2 && py < FIRST_Y + ROW_H/2) return SETTINGS_BLUETOOTH;
    if (py >= FIRST_Y + ROW_H/2 && py < FIRST_Y + 3*ROW_H/2) return SETTINGS_HOTSPOT;
    if (py >= DEVICES_Y - 40 && py < DEVICES_Y + 40) {
        if (px >= SEARCH_X-SEARCH_W/2-10 && px < SEARCH_X+SEARCH_W/2+10) {
            if (searching(s)) return SETTINGS_CANCEL_SEARCH;
            if (can_discover(s)) return SETTINGS_DISCOVER;
        }
        if (s->page && px >= PREVIOUS_X-40 && px < PREVIOUS_X+40) return SETTINGS_PREVIOUS;
        if (s->page + 1 < pages(s) && px >= NEXT_X-40 && px < NEXT_X+40) return SETTINGS_NEXT;
    }
    if (py >= LIST_Y && py < LIST_Y + device_rows(s) * DEVICE_ROW_H) {
        int row = (int)(py - LIST_Y) / DEVICE_ROW_H;
        size_t index = s->page * SETTINGS_ROWS + row;
        const PairedDevices *list = visible_devices(s);
        if (index < list->count) {
            const PairedDevice *d = &list->items[index];
            if (searching(s)) {
                if (px >= FORGET_X-92 && px < FORGET_X+92)
                    return can_pair(s, d) ? SETTINGS_PAIR + row : SETTINGS_DISABLED;
                return SETTINGS_NONE;
            }
            if (px >= CONNECT_X-86 && px < CONNECT_X+86)
                return can_connect(s, d) ? SETTINGS_CONNECT + row : SETTINGS_DISABLED;
            if (px >= FORGET_X-92 && px < FORGET_X+92)
                return can_forget(d) ? SETTINGS_FORGET + row : SETTINGS_DISABLED;
        }
    }
    SettingsAction win = window_action(s, px, py);
    if (win != SETTINGS_NONE) return win;
    return SETTINGS_NONE;
}

void settings_activate(AllPlaySettings *s, SettingsAction action) {
    if (action == SETTINGS_DISCOVER || (action >= SETTINGS_PAIR && action < SETTINGS_PAIR + SETTINGS_ROWS)) {
        // A new snapshot can arrive between the last repaint and release.
        // As on a refresh during a press, discard a stale row selection.
        s->next_refresh = 0;
        if (settings_refresh(s) || s->confirm_id[0] || !can_discover(s)) return;
        if (action == SETTINGS_DISCOVER) {
            if (searching(s)) return;
            if (ask_allplay_rootd("discover", s->devices.adapter)) {
                settings_clear_hotspot_info(s);
                s->scroll_y = 0;
                strcpy(s->search.phones.adapter, s->devices.adapter);
                s->search.hci = s->radios.hci;
                s->search.wait_until = now_ms() + 5000;
                s->search.previous_page = s->page;
                s->page = 0;
                s->notice = NULL;
                return;
            }
        } else {
            size_t index = s->page * SETTINGS_ROWS + (action - SETTINGS_PAIR);
            if (!searching(s) || index >= s->search.phones.count) return;
            const PairedDevice *d = &s->search.phones.items[index];
            if (!can_pair(s, d)) return;
            if (phone_request(s, d, "pair")) {
                strcpy(s->search.requested, d->id);
                s->notice = NULL;
                return;
            }
        }
        s->notice = "请求发送失败，请稍后重试";
        s->notice_until = now_ms() + 3500;
        return;
    }
    if (action >= SETTINGS_CONNECT && action < SETTINGS_FORGET + SETTINGS_ROWS) {
        if (searching(s)) return;
        bool forget = action >= SETTINGS_FORGET;
        int row = action - (forget ? SETTINGS_FORGET : SETTINGS_CONNECT);
        size_t index = s->page * SETTINGS_ROWS + row;
        if (index >= s->devices.count || s->confirm_id[0]) return;
        const PairedDevice *d = &s->devices.items[index];
        if (forget && can_forget(d)) {
            settings_clear_hotspot_info(s);
            strcpy(s->confirm_id, d->id);
        } else if (!forget && can_connect(s, d)) device_request(s, d, false);
        return;
    }
    if (action >= SETTINGS_SPEED_MODE && action < SETTINGS_SPEED_PLACE + ALLPLAY_SPEED_PLACES) {
        if (s->tab != TAB_VEHICLE || !s->open || searching(s) || s->confirm_id[0]) return;
        if (action < SETTINGS_SPEED_PLACE) s->speed_mode = action - SETTINGS_SPEED_MODE;
        else s->speed_place = action - SETTINGS_SPEED_PLACE;
        return;
    }
    if (action >= SETTINGS_LYRICS_LINES && action < SETTINGS_LYRICS_LINES + ALLPLAY_LYRICS_CHOICES) {
        if (s->tab != TAB_MUSIC || !s->open || searching(s) || s->confirm_id[0]) return;
        s->lyrics.lines = action - SETTINGS_LYRICS_LINES;
        return;
    }
    switch (action) {
    case SETTINGS_OPEN:
        s->open = true;
        s->next_refresh = 0;
        settings_refresh(s);
        s->confirm_id[0] = 0;
        s->notice = NULL;
        s->page = 0;
        s->scroll_y = 0;
        break;
    case SETTINGS_CANCEL_SEARCH: end_search(s, true); break;
    case SETTINGS_BACK:
        s->scroll_y = 0;
        if (searching(s)) end_search(s, true);
        else {
            settings_clear_hotspot_info(s);
            s->open = false;
        }
        break;
    case SETTINGS_TAB_CARPLAY:
    case SETTINGS_TAB_WINDOW:
    case SETTINGS_TAB_MUSIC:
    case SETTINGS_TAB_VEHICLE:
        if (!s->open || s->confirm_id[0]) break;
        if (searching(s)) end_search(s, true);
        settings_clear_hotspot_info(s);
        s->notice = NULL;
        s->page = 0;
        s->scroll_y = 0;
        s->tab = action - SETTINGS_TAB_CARPLAY;
        break;
    case SETTINGS_LYRICS:
    case SETTINGS_LYRICS_EARLIER:
    case SETTINGS_LYRICS_LATER:
        if (s->tab != TAB_MUSIC || !s->open || searching(s) || s->confirm_id[0]) break;
        if (action == SETTINGS_LYRICS) s->lyrics.enabled = !s->lyrics.enabled;
        if (action == SETTINGS_LYRICS_EARLIER && s->lyrics.delay > -ALLPLAY_LYRICS_MAX_DELAY) --s->lyrics.delay;
        if (action == SETTINGS_LYRICS_LATER && s->lyrics.delay < ALLPLAY_LYRICS_MAX_DELAY) ++s->lyrics.delay;
        break;
    case SETTINGS_LYRICS_SMALLER:
    case SETTINGS_LYRICS_LARGER:
    case SETTINGS_LYRICS_LIGHTER:
    case SETTINGS_LYRICS_DARKER: {
        AllPlayLyricsSettings *l = &s->lyrics;
        if (s->tab != TAB_MUSIC || !s->open || searching(s) || s->confirm_id[0]) break;
        if (action == SETTINGS_LYRICS_SMALLER && l->size >= ALLPLAY_LYRICS_MIN_SIZE + ALLPLAY_LYRICS_SIZE_STEP)
            l->size -= ALLPLAY_LYRICS_SIZE_STEP;
        if (action == SETTINGS_LYRICS_LARGER && l->size + ALLPLAY_LYRICS_SIZE_STEP <= ALLPLAY_LYRICS_MAX_SIZE)
            l->size += ALLPLAY_LYRICS_SIZE_STEP;
        if (action == SETTINGS_LYRICS_LIGHTER && l->shade > 0) --l->shade;
        if (action == SETTINGS_LYRICS_DARKER && l->shade < ALLPLAY_LYRICS_MAX_SHADE) ++l->shade;
        break;
    }
    case SETTINGS_LYRICS_BUTTON:
        if (s->open || !s->lyrics.enabled) break;
        if (s->on_player)
            s->lyrics.player = s->lyrics.player == ALLPLAY_LYRICS_ON_COVER ? ALLPLAY_LYRICS_SPREAD :
                               s->lyrics.player == ALLPLAY_LYRICS_SPREAD ? ALLPLAY_LYRICS_NOT_PLAYER : ALLPLAY_LYRICS_ON_COVER;
        else { // the next place, and none after the last
            unsigned *place = s->layout_flags & ALLPLAY_WIDE ? &s->lyrics.full : &s->lyrics.narrow;
            *place = (*place + 1) % ALLPLAY_LYRICS_PLACES;
        }
        break;
    case SETTINGS_MEDIA_CARD:
        if (s->tab != TAB_MUSIC || !s->open || searching(s) || s->confirm_id[0]) break;
        s->media_card = !s->media_card;
        break;
    case SETTINGS_STATS:
        if (s->tab != TAB_VEHICLE || !s->native || !s->open || searching(s) || s->confirm_id[0]) break;
        s->show_stats = !s->show_stats;
        break;
    case SETTINGS_BLUETOOTH:
        end_search(s, true);
        toggle(&s->bluetooth, "bluetooth");
        break;
    case SETTINGS_HOTSPOT:
        settings_clear_hotspot_info(s);
        toggle(&s->hotspot, "hotspot");
        break;
    case SETTINGS_STATUS_SETTINGS:
    case SETTINGS_STATUS_TEXT:
    case SETTINGS_FIXED_SIZE:
    case SETTINGS_AUTO_RESTORE:
    case SETTINGS_DELAY_DECREASE:
    case SETTINGS_DELAY_INCREASE:
        if (s->tab != 1 || !s->native || !s->open || searching(s) || s->confirm_id[0]) break;
        if (action == SETTINGS_STATUS_SETTINGS) s->status_settings = !s->status_settings;
        if (action == SETTINGS_STATUS_TEXT) s->status_text = !s->status_text;
        if (action == SETTINGS_FIXED_SIZE) s->fixed_size = !s->fixed_size;
        if (action == SETTINGS_AUTO_RESTORE) s->auto_restore = !s->auto_restore;
        if (action == SETTINGS_DELAY_DECREASE && s->restore_seconds > ALLPLAY_RESTORE_MIN_SECONDS)
            --s->restore_seconds;
        if (action == SETTINGS_DELAY_INCREASE && s->restore_seconds < ALLPLAY_RESTORE_MAX_SECONDS)
            ++s->restore_seconds;
        break;
    case SETTINGS_GEOFENCE:
        if (!s->native || !s->open || searching(s) || s->confirm_id[0]) break;
        s->geofence = !s->geofence;
        break;
    case SETTINGS_VA_BLOCK_ON:
    case SETTINGS_VA_BLOCK_OFF:
    case SETTINGS_SIM_SHARE_ON:
    case SETTINGS_SIM_SHARE_OFF: {
        if (!s->open || searching(s) || s->confirm_id[0]) break;
        long long now = now_ms();
        refresh_switches(s, now);
        bool sim = action == SETTINGS_SIM_SHARE_ON || action == SETTINGS_SIM_SHARE_OFF;
        if (action != confirmed_action(s, sim)) break;
        ConfirmedSwitch *control = sim ? &s->sim_share : &s->va_block;
        bool sent = ask_allplay_rootd(sim ? "sim-share" : "va-block", control->state ? "off" : "on");
        if (sim && sent) settings_clear_hotspot_info(s);
        control->wait_until = sent ? now + 3000 : 0;
        control->error = sent ? NULL : "发送失败，请重试";
        break;
    }
    case SETTINGS_PREVIOUS: if (s->page) --s->page; break;
    case SETTINGS_NEXT: if (s->page + 1 < pages(s)) ++s->page; break;
    case SETTINGS_KEEP: s->confirm_id[0] = 0; break;
    case SETTINGS_CONFIRM: {
        const PairedDevice *d = confirmation(s);
        if (d) device_request(s, d, true);
        s->confirm_id[0] = 0;
        break;
    }
    default: break;
    }
}

// Shared light palette for the settings page, device list and confirmation.
enum {
    PAGE_BG = 0xf4f5f6, SURFACE = 0xffffff, SUBTLE = 0xedeef0,
    INK = 0x202124, SECONDARY = 0x666a70, SECTION = 0x44474c,
    ICON = 0x41454b, DIVIDER = 0xe6e7e9, MUTED = 0x85888d,
    CONNECTED = 0x18a058, PENDING = 0xd58a15, FAILED = 0xd64545
};

static void color(cairo_t *c, unsigned rgb) {
    cairo_set_source_rgb(c, (rgb >> 16) / 255., ((rgb >> 8) & 255) / 255., (rgb & 255) / 255.);
}

static void disc(cairo_t *c, double x, double y, double r, unsigned rgb) {
    color(c, rgb);
    cairo_arc(c, x, y, r, 0, tau);
    cairo_fill(c);
}

static void label(cairo_t *c, const char *text, int x, int y, int size, bool bold, unsigned rgb) {
    color(c, rgb);
    cairo_select_font_face(c, "Noto Sans CJK SC", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(c, size);
    cairo_font_extents_t ext;
    cairo_font_extents(c, &ext);
    cairo_move_to(c, x, y + (ext.ascent - ext.descent) / 2);
    cairo_show_text(c, text);
    cairo_new_path(c);
}

static void gear_icon(cairo_t *c, int x, int y, double scale) {
    cairo_save(c);
    cairo_translate(c, x, y);
    cairo_scale(c, scale, scale);
    cairo_set_line_width(c, 3.5);
    for (int i = 0; i < 8; ++i) {
        cairo_rotate(c, tau/8);
        cairo_line_to(c, 16, -6);
        cairo_line_to(c, 21, -4);
        cairo_line_to(c, 21, 4);
        cairo_line_to(c, 16, 6);
    }
    cairo_close_path(c);
    cairo_new_sub_path(c);
    cairo_arc(c, 0, 0, 7, 0, tau);
    cairo_stroke(c);
    cairo_restore(c);
}

static void width_icon(cairo_t *c, int x, int y, bool wide) {
    cairo_set_line_width(c, 3);
    for (int i = 0; i < 4; ++i) {
        int dx = (i & 1) ? 1 : -1, dy = (i & 2) ? 1 : -1;
        int r = wide ? 5 : 15, end = wide ? 15 : 5;
        cairo_move_to(c, x + dx*end, y + dy*r);
        cairo_line_to(c, x + dx*r, y + dy*r);
        cairo_line_to(c, x + dx*r, y + dy*end);
    }
    cairo_stroke(c);
}

// Filled while the lyrics are on.
static void lyrics_icon(cairo_t *c, int x, int y, bool on) {
    carplay_rounded(c, x, y, 34, 30, 7);
    if (on) cairo_fill(c);
    else {
        cairo_set_line_width(c, 2.5);
        cairo_stroke(c);
    }
    cairo_save(c);
    if (on) cairo_set_operator(c, CAIRO_OPERATOR_DEST_OUT);
    carplay_label(c, "词", x, y, 21, true);
    cairo_restore(c);
}

static void toolbar(cairo_t *c, const AllPlaySettings *s) {
    const SettingsBar bar = s->bar;
    const unsigned ink = s->status_page ? INK : 0xffffff;
    int w = bar.w, h = bar.h;
    if (bar.position == SETTINGS_CORNER) {
        color(c, ink);
        gear_icon(c, w/2, h/2, 1);
        return;
    }

    const bool rail = bar.position == SETTINGS_RAIL;
    const SettingsAction action = width_action(s->layout_flags);
    const bool labels = s->status_page || s->status_text;
    int items[BAR_MAX];
    const int count = bar_items(s, bar.position, items);
    for (int i = 0; i < count; ++i) {
        const int center = bar.step / 2 + i * bar.step;
        int cx = rail ? w/2 : center, cy = rail ? center : h/2;
        int ix = labels ? cx - (rail ? 0 : 35) : cx;
        int iy = labels ? cy - (rail ? 13 : 0) : cy;
        const char *text = "设置";
        color(c, ink);
        if (items[i] == BAR_WIDTH) {
            if (action == SETTINGS_DISABLED) color(c, 0x999999);
            width_icon(c, ix, iy, action == SETTINGS_SHRINK);
            text = action == SETTINGS_SHRINK ? "收窄" : "全屏";
        } else if (items[i] == BAR_LYRICS) {
            const unsigned place = lyrics_place_for_bar(s);
            const int result = place ? settings_lyrics_result(s) : 0;
            if (result == 2) color(c, 0xb4b6ba);
            if (result == 1) color(c, 0x7ddaff);
            lyrics_icon(c, ix, iy, place != ALLPLAY_LYRICS_HIDDEN);
            // The number of dots denotes the position. Search has its own tint.
            if (result != 2 && place < ALLPLAY_LYRICS_PLACES)
                for (int k = 0; k < (int)place; ++k)
                    disc(c, ix + 6 * (2 * k + 1 - (int)place), iy - 22, 3, ink);
            text = "歌词";
        } else gear_icon(c, ix, iy, .78);
        if (labels)
            carplay_label(c, text, cx + (rail ? 0 : 19), cy + (rail ? 19 : 0), rail ? 19 : 24, true);
    }
}

static void arrow(cairo_t *c, int x, int y, int dx, bool active) {
    color(c, active ? INK : 0xbabdc2);
    cairo_set_line_width(c, 4);
    cairo_move_to(c, x - dx/2, y - 12);
    cairo_line_to(c, x + dx/2, y);
    cairo_line_to(c, x - dx/2, y + 12);
    cairo_stroke(c);
}

static void divider(cairo_t *c, int y) {
    color(c, DIVIDER);
    cairo_rectangle(c, 188, y, PAGE_W - MARGIN - 220, 1);
    cairo_fill(c);
}

static void draw_switch(cairo_t *c, int y, bool on) {
    carplay_rounded(c, SWITCH_X, y, 96, 54, 27);
    color(c, on ? 0x21b667 : 0xc7c9cd);
    cairo_fill(c);
    disc(c, SWITCH_X + (on ? 21 : -21), y, 22, SURFACE);
}

static void wireless_row(cairo_t *c, bool bluetooth, const AllPlaySettings *s) {
    const SettingsSwitch *state = bluetooth ? &s->bluetooth : &s->hotspot;
    int y = bluetooth ? FIRST_Y : FIRST_Y + ROW_H;
    cairo_save(c);
    cairo_translate(c, 128, y);
    color(c, PAGE_BG);
    carplay_rounded(c, 0, 0, 66, 66, 18);
    cairo_fill(c);
    color(c, ICON);
    cairo_set_line_width(c, 3.5);
    if (bluetooth) {
        cairo_move_to(c, -10, -10);
        cairo_line_to(c, 11, 9);
        cairo_line_to(c, 0, 19);
        cairo_line_to(c, 0, -19);
        cairo_line_to(c, 11, -9);
        cairo_line_to(c, -10, 10);
        cairo_stroke(c);
    } else {
        for (int r = 12; r <= 28; r += 8) {
            cairo_arc(c, 0, 14, r, -.375*tau, -.125*tau);
            cairo_stroke(c);
        }
        disc(c, 0, 13, 3, ICON);
    }
    cairo_restore(c);
    label(c, bluetooth ? "CarPlay 蓝牙" : "Wi-Fi 热点", 188, y-18, 30, true, INK);
    label(c, bluetooth ? "开启后，已配对的 iPhone 靠近时自动重连" : "为无线 CarPlay 提供网络连接",
          188, y+23, 22, false, SECONDARY);
    const RootdRadios r = s->radios;
    char name[40];
    const char *detail = "设备状态未知";
    bool error = false;
    if (bluetooth) {
        if (r.hci == HCI_MISSING) {
            detail = "无可用蓝牙设备";
            error = true;
        } else if (r.hci >= 0) {
            const char *seat = r.role == ADAPTER_REAR ? "后排 · " :
                               r.role == ADAPTER_FRONT ? "前排 · " : "";
            snprintf(name, sizeof name, "%shci%d", seat, r.hci);
            detail = name;
        } else if (state->pending) {
            detail = state->starting ? "正在识别蓝牙设备" : NULL;
        }
    } else {
        switch (r.wifi) {
        case WIFI_MISSING: detail = "无可用热点设备"; error = true; break;
        case WIFI_NO_LINK: detail = "热点接口未就绪"; error = true; break;
        case WIFI_STANDBY: detail = "热点待机"; break;
        case WIFI_READY: detail = "热点已就绪"; break;
        case WIFI_STARTING: detail = "热点准备中"; break;
        case WIFI_UNKNOWN: break;
        }
    }
    if (state->pending) {
        const char *progress = state->starting && r.hci != HCI_MISSING ? "服务启动中" : "切换中";
        label(c, progress, SWITCH_X-178, y-14, 22, false, SECONDARY);
    } else if (state->unknown && (bluetooth ? r.hci != HCI_UNKNOWN : r.wifi != WIFI_UNKNOWN)) {
        label(c, "状态未知", SWITCH_X-178, y-14, 22, false, SECONDARY);
    }
    draw_switch(c, y-14, state->on);
    color(c, error ? FAILED : SECONDARY);
    if (!bluetooth && r.wifi == WIFI_READY && s->network.ifname[0]) {
        // Center short endpoints under the track. Longer names can use the
        // space to its left, keeping the final IPv4 octet inside the card.
        snprintf(name, sizeof name, "%s · %s", s->network.ifname, s->network.ip);
        cairo_select_font_face(c, "Noto Sans CJK SC", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(c, 18);
        cairo_text_extents_t ext;
        cairo_text_extents(c, name, &ext);
        double right = PAGE_W - MARGIN - 18;
        double center = SWITCH_X;
        if (center + ext.width / 2 > right) center = right - ext.width / 2;
        carplay_label(c, name, center, y+29, 18, false);
    } else if (detail) {
        carplay_label(c, detail, SWITCH_X, y+29, 19, false);
    }
}

static void phone(cairo_t *c, int x, int y, double scale) {
    cairo_save(c);
    cairo_translate(c, x, y);
    cairo_scale(c, scale, scale);
    color(c, ICON);
    cairo_set_line_width(c, 3);
    carplay_rounded(c, 0, 0, 26, 42, 6);
    cairo_move_to(c, -4, 15);
    cairo_line_to(c, 4, 15);
    cairo_stroke(c);
    cairo_restore(c);
}

static void device_name(cairo_t *c, const PairedDevice *d, int x, int y, int width, bool center) {
    // Keep long UTF-8 aliases clear of the buttons, including in the prompt.
    cairo_save(c);
    cairo_rectangle(c, center ? x - width/2 : x, y-22, width, 44);
    cairo_clip(c);
    char name[sizeof d->name + 3];
    strcpy(name, d->name);
    size_t len = strlen(name);
    cairo_select_font_face(c, "Noto Sans CJK SC", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(c, 28);
    cairo_text_extents_t ext;
    while (len) {
        cairo_text_extents(c, name, &ext);
        if (ext.width <= width) break;
        do --len; while (len && ((unsigned char)name[len] & 0xc0) == 0x80);
        strcpy(name + len, "…");
    }
    if (center) {
        color(c, INK);
        carplay_label(c, name, x, y, 28, true);
    } else label(c, name, x, y, 28, true, INK);
    cairo_restore(c);
}

static void button(cairo_t *c, int x, int y, int w, int h, const char *title,
                   unsigned bg, unsigned fg, bool enabled) {
    color(c, enabled ? bg : SUBTLE);
    carplay_rounded(c, x, y, w, h, h/2);
    cairo_fill(c);
    color(c, enabled ? fg : MUTED);
    carplay_label(c, title, x, y, 24, true);
}

static void device_row(cairo_t *c, const AllPlaySettings *s, const PairedDevice *d, int y) {
    const unsigned f = d->flags;
    bool scan = searching(s);
    bool waiting = scan && ((f & DEVICE_CONNECTING) || !strcmp(s->search.requested, d->id));
    bool eligible = scan && can_pair(s, d);
    const char *status = "未连接";
    unsigned tint = 0x96999e;
    if (scan) {
        status = waiting ? "等待 iPhone 确认" : (f & DEVICE_BLOCKED) ? "蓝牙已阻止" :
                 eligible ? "可配对" : "暂不可配对";
        if (waiting) tint = PENDING;
        else if (f & DEVICE_BLOCKED) tint = FAILED;
    } else if (f & DEVICE_ACTIVE) {
        status = "CarPlay 已连接";
        tint = CONNECTED;
    } else if (f & DEVICE_REMOVING) {
        status = "正在取消配对";
        tint = PENDING;
    } else if (f & DEVICE_BLOCKED) {
        status = "蓝牙已阻止";
        tint = FAILED;
    } else if (f & DEVICE_CONNECTING) {
        status = "CarPlay 连接中";
        tint = PENDING;
    } else if (f & DEVICE_CONNECTED) {
        status = "蓝牙已连接";
        tint = 0x4d796d;
    }
    const char *detail = "";
    if (!scan) {
        if (f & DEVICE_ACTIVE) detail = " · 请先结束投屏再取消配对";
        else if (f & (DEVICE_REMOVE_FAILED | DEVICE_CONNECT_FAILED)) {
            detail = f & DEVICE_REMOVE_FAILED ? " · 取消配对失败" : " · CarPlay 连接失败";
            tint = FAILED;
        } else if (!(f & DEVICE_IAP)) detail = " · 无 CarPlay 服务";
    }

    color(c, PAGE_BG);
    carplay_rounded(c, 128, y, 66, 66, 18);
    cairo_fill(c);
    phone(c, 128, y, .88);
    device_name(c, d, 188, y-20, 504, false);
    disc(c, 193, y+21, 5, tint);
    char line[160];
    snprintf(line, sizeof line, "%s  ·  %.2s:%.2s%s", status, d->id+12, d->id+15, detail);
    label(c, line, 208, y+21, 21, false, SECONDARY);
    if (scan) {
        button(c, FORGET_X, y, 168, 66, waiting ? "等待确认" : "配对", 0xe5f5eb, 0x117440, eligible);
        return;
    }
    const char *connect = f & DEVICE_ACTIVE ? "已连接" : f & DEVICE_CONNECTING ? "连接中" : "连接";
    button(c, CONNECT_X, y, 156, 66, connect, 0xe5f5eb, 0x117440, can_connect(s, d));
    button(c, FORGET_X, y, 168, 66, "取消配对", 0xffeeee, 0xb52d2d, can_forget(d));
}

static void confirm_forget(cairo_t *c, const PairedDevice *d) {
    cairo_set_source_rgba(c, .08, .08, .09, .26);
    cairo_paint(c);
    color(c, SURFACE);
    carplay_rounded(c, PAGE_W/2, PAGE_H/2, 758, 364, 32);
    cairo_fill(c);
    color(c, INK);
    carplay_label(c, "取消与这台设备的配对？", PAGE_W/2, PAGE_H/2 - 124, 32, true);
    device_name(c, d, PAGE_W/2, PAGE_H/2 - 62, 652, true);
    char address[DEVICE_ID_SIZE];
    strcpy(address, d->id);
    for (char *p = address; *p; ++p) if (*p == '_') *p = ':';
    color(c, SECONDARY);
    carplay_label(c, address, PAGE_W/2, PAGE_H/2 - 20, 21, false);
    carplay_label(c, "车机会移除此设备，以后连接需要重新配对。", PAGE_W/2, PAGE_H/2 + 25, 23, false);
    button(c, KEEP_X, CONFIRM_Y, 306, 80, "保留配对", SUBTLE, INK, true);
    button(c, CONFIRM_X, CONFIRM_Y, 306, 80, "确认取消配对", 0xc83535, 0xffffff, true);
}

static void segments(cairo_t *c, int y, const char *const names[SEGMENTS], unsigned chosen) {
    carplay_rounded(c, SEGMENTS_X + SEGMENTS * SEGMENT_W / 2, y, SEGMENTS * SEGMENT_W, 54, 27);
    color(c, SUBTLE);
    cairo_fill(c);
    for (unsigned i = 0; i < SEGMENTS; ++i) {
        const int x = SEGMENTS_X + SEGMENT_W / 2 + (int)i * SEGMENT_W;
        if (i == chosen) {
            carplay_rounded(c, x, y, SEGMENT_W - 6, 48, 24);
            color(c, 0x21b667);
            cairo_fill(c);
        }
        color(c, i == chosen ? SURFACE : SECONDARY);
        carplay_label(c, names[i], x, y, 24, true);
    }
}

static void begin_advanced_icon(cairo_t *c, int y) {
    cairo_save(c);
    cairo_translate(c, 128, y);
    color(c, PAGE_BG);
    carplay_rounded(c, 0, 0, 60, 60, 17);
    cairo_fill(c);
    color(c, ICON);
    cairo_set_line_width(c, 3);
}

static void draw_confirmed_switch(cairo_t *c, int y, const ConfirmedSwitch *control) {
    if (control->state < 0) {
        color(c, MUTED);
        carplay_label(c, "不可用", SWITCH_X, y, 22, false);
        return;
    }
    if (control->wait_until)
        label(c, "切换中", SWITCH_X - 154, y, 22, false, SECONDARY);
    else if (control->error)
        label(c, control->error, SWITCH_X - 230, y, 21, false, FAILED);
    draw_switch(c, y, control->state > 0);
}

static void draw_va_block(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_move_to(c, 0, -18);
    cairo_line_to(c, 15, -12);
    cairo_curve_to(c, 15, 3, 14, 11, 0, 19);
    cairo_curve_to(c, -14, 11, -15, 3, -15, -12);
    cairo_close_path(c);
    cairo_move_to(c, -6, -1);
    cairo_line_to(c, 6, -1);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "屏蔽 OTA 更新", 188, y - 13, 30, true, INK);
    label(c, "开启后还会关闭遥测强制升级和强制重启。", 188, y + 18, 21, false, SECONDARY);
    draw_confirmed_switch(c, y, &s->va_block);
}

static void hotspot_detail(cairo_t *c, int y, const char *title, const char *value) {
    label(c, title, 188, y, 21, false, SECONDARY);
    // The preceding label selected the same typeface and size. Fit even
    // a 64-character value without ellipsis or a formatted password copy.
    cairo_text_extents_t ext;
    cairo_text_extents(c, value, &ext);
    double width = ext.x_bearing + ext.width;
    double room = PAGE_W - MARGIN - 40 - 300;
    cairo_save(c);
    cairo_translate(c, 300, y);
    if (width > room) cairo_scale(c, room / width, 1);
    label(c, value, 0, 0, 21, false, INK);
    cairo_restore(c);
}

static void draw_sim_share(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_move_to(c, -14, -18);
    cairo_line_to(c, 4, -18);
    cairo_line_to(c, 14, -8);
    cairo_line_to(c, 14, 18);
    cairo_line_to(c, -14, 18);
    cairo_close_path(c);
    cairo_stroke(c);
    carplay_rounded(c, 0, 4, 15, 14, 3);
    cairo_move_to(c, 0, -3);
    cairo_line_to(c, 0, 11);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "热点共享 SIM 流量", 188, y-15, 28, true, INK);
    label(c, "连接热点的设备上网时会消耗车载流量", 188, y+18, 21, false, SECONDARY);
    if (hotspot_info_height(s)) {
        hotspot_detail(c, y+51, "热点名称", s->hotspot_info.value.ssid);
        hotspot_detail(c, y+82, "热点密码", s->hotspot_info.value.password);
    }
    draw_confirmed_switch(c, y, &s->sim_share);
    if (s->sim_share.wait_until || s->sim_share.error) return;
    const char *status;
    unsigned tint = PENDING;
    switch (s->sim_share.state) {
    case SIM_SHARE_WAIT_AP: status = "等待热点"; break;
    case SIM_SHARE_WAIT_CELL: status = "等待蜂窝网络"; break;
    case SIM_SHARE_ACTIVE: status = "共享中"; tint = CONNECTED; break;
    case SIM_SHARE_ERROR: status = "配置异常"; tint = FAILED; break;
    default: return;
    }
    disc(c, SWITCH_X - 222, y, 5, tint);
    label(c, status, SWITCH_X - 206, y, 22, false, tint == FAILED ? FAILED : SECONDARY);
}

static void draw_geofence(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_arc(c, 0, -5, 12, 0, tau);
    cairo_stroke(c);
    cairo_arc(c, 0, -5, 4, 0, tau);
    cairo_stroke(c);
    cairo_move_to(c, -9, 4);
    cairo_line_to(c, 0, 18);
    cairo_line_to(c, 9, 4);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "解除服务模式地理围栏", 188, y, 30, true, INK);
    draw_switch(c, y, s->geofence);
}

static void draw_status_settings(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_rounded(c, 0, 0, 40, 32, 6);
    cairo_stroke(c);
    cairo_move_to(c, -20, -8);
    cairo_line_to(c, 20, -8);
    cairo_stroke(c);
    cairo_arc(c, 11, -16, 3, 0, tau);
    cairo_fill(c);
    cairo_arc(c, 0, 4, 6, 0, tau);
    cairo_stroke(c);
    cairo_arc(c, 0, 4, 2, 0, tau);
    cairo_fill(c);
    cairo_restore(c);
    label(c, "CarPlay 状态栏设置入口", 188, y - 13, 30, true, INK);
    label(c, "显示或隐藏 CarPlay 界面上的设置按钮", 188, y + 18, 21, false, SECONDARY);
    draw_switch(c, y, s->status_settings);
}

static void draw_status_text(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_rounded(c, 0, 0, 40, 26, 6);
    cairo_stroke(c);
    cairo_move_to(c, -12, -5);
    cairo_line_to(c, -2, -5);
    cairo_move_to(c, 2, -5);
    cairo_line_to(c, 12, -5);
    cairo_move_to(c, -12, 5);
    cairo_line_to(c, 6, 5);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "设置及全屏文本", 188, y - 13, 30, true, INK);
    label(c, "显示或隐藏状态栏「设置」和「全屏」文字", 188, y + 18, 21, false, SECONDARY);
    draw_switch(c, y, s->status_text);
}

static void draw_stats(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_set_line_width(c, 2.5);
    cairo_move_to(c, -17, 14);
    cairo_line_to(c, 17, 14);
    cairo_stroke(c);
    carplay_rounded(c, -10, 5, 7, 12, 2);
    cairo_fill(c);
    carplay_rounded(c, 0, -1, 7, 24, 2);
    cairo_fill(c);
    carplay_rounded(c, 10, 3, 7, 16, 2);
    cairo_fill(c);
    cairo_restore(c);
    label(c, "调试信息", 188, y - 13, 30, true, INK);
    label(c, "在 CarPlay 画面显示解码与帧率等调试信息", 188, y + 18, 21, false, SECONDARY);
    draw_switch(c, y, s->show_stats);
}

static void draw_fixed_size(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_rounded(c, 0, 0, 40, 34, 5);
    cairo_stroke(c);
    cairo_arc(c, 0, -3, 5, tau/2, tau);
    cairo_line_to(c, 5, 0);
    cairo_line_to(c, -5, 0);
    cairo_close_path(c);
    cairo_stroke(c);
    carplay_rounded(c, 0, 5, 17, 11, 2);
    cairo_fill(c);
    cairo_restore(c);
    label(c, "固定窗口大小", 188, y - 13, 30, true, INK);
    label(c, "关闭窗口自适应缩放，保持手动选择", 188, y + 18, 21, false, SECONDARY);
    draw_switch(c, y, s->fixed_size);
}

static void draw_auto_restore(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_rounded(c, 0, 0, 38, 30, 5);
    cairo_stroke(c);
    cairo_move_to(c, -4, -8);
    cairo_line_to(c, 8, 0);
    cairo_line_to(c, -4, 8);
    cairo_close_path(c);
    cairo_fill(c);
    cairo_restore(c);
    label(c, "上车自动恢复窗口", 188, y, 30, true, INK);
    draw_switch(c, y, s->auto_restore);
}

static void delay_button(cairo_t *c, int x, int y, bool plus, bool enabled) {
    disc(c, x, y, 32, enabled ? 0xe5f5eb : SUBTLE);
    color(c, enabled ? 0x117440 : MUTED);
    cairo_set_line_width(c, 3.5);
    cairo_move_to(c, x-12, y);
    cairo_line_to(c, x+12, y);
    if (plus) {
        cairo_move_to(c, x, y-12);
        cairo_line_to(c, x, y+12);
    }
    cairo_stroke(c);
}

static void draw_restore_delay(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_arc(c, 0, 0, 18, 0, tau);
    cairo_stroke(c);
    cairo_move_to(c, 0, -10);
    cairo_line_to(c, 0, 0);
    cairo_line_to(c, 8, 5);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "恢复全屏延时", 188, y, 30, true, INK);
    delay_button(c, DELAY_X-DELAY_STEP, y, false, s->restore_seconds > ALLPLAY_RESTORE_MIN_SECONDS);
    delay_button(c, DELAY_X+DELAY_STEP, y, true, s->restore_seconds < ALLPLAY_RESTORE_MAX_SECONDS);
    char seconds[24];
    snprintf(seconds, sizeof seconds, "%u 秒", s->restore_seconds);
    color(c, INK);
    carplay_label(c, seconds, DELAY_X, y, 28, true);
}

static void draw_speed_hud(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_arc(c, 0, 0, 18, 0, tau);
    cairo_stroke(c);
    cairo_set_line_width(c, 2);
    const double ticks[8][4] = {
        {0, -11, 0, -14}, {8, -8, 10, -10}, {11, 0, 14, 0}, {8, 8, 10, 10},
        {0, 11, 0, 14}, {-8, 8, -10, 10}, {-11, 0, -14, 0}, {-8, -8, -10, -10}
    };
    for (int i = 0; i < 8; ++i) {
        cairo_move_to(c, ticks[i][0], ticks[i][1]);
        cairo_line_to(c, ticks[i][2], ticks[i][3]);
    }
    cairo_stroke(c);
    cairo_set_line_width(c, 3);
    cairo_move_to(c, -2, 2);
    cairo_line_to(c, 9, -9);
    cairo_stroke(c);
    disc(c, 0, 0, 2.5, ICON);
    cairo_restore(c);
    static const char *const modes[] = {"关闭", "仅全屏", "始终"};
    label(c, "车速显示", 188, y - 13, 30, true, INK);
    label(c, "在 CarPlay 画面上显示实时车速", 188, y + 18, 21, false, SECONDARY);
    segments(c, y, modes, s->speed_mode);
}

static void draw_speed_place(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_rounded(c, 0, 0, 40, 30, 5);
    cairo_stroke(c);
    cairo_move_to(c, -10, -15);
    cairo_line_to(c, -10, 15);
    cairo_stroke(c);
    disc(c, 10, -5, 4.5, ICON);
    cairo_restore(c);
    static const char *const places[] = {"侧栏", "右上", "右中"};
    label(c, "车速位置", 188, y - 13, 30, true, INK);
    label(c, "侧栏放在时间下方，另外两个放在地图右边", 188, y + 18, 21, false, SECONDARY);
    segments(c, y, places, s->speed_place);
}

static void draw_lyrics(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    lyrics_icon(c, 0, 0, false);
    cairo_restore(c);
    label(c, "歌词显示", 188, y - 13, 30, true, INK);
    label(c, "按侧栏的歌词按钮换位置，播放页和其他界面分开记", 188, y + 18, 21, false, SECONDARY);
    draw_switch(c, y, s->lyrics.enabled);
}

// Lines of text, with the current one in the middle.
static void lines_icon(cairo_t *c, int y, int lines) {
    begin_advanced_icon(c, y);
    for (int i = 0; i < lines; ++i) {
        const int at = 9 * (2 * i - lines + 1) / 2;
        const bool current = i == (lines - 1) / 2;
        cairo_set_line_width(c, current ? 4 : 2.5);
        cairo_move_to(c, current ? -18 : -11, at);
        cairo_line_to(c, current ? 18 : 11, at);
        cairo_stroke(c);
    }
    cairo_restore(c);
}

static void draw_lines(cairo_t *c, const AllPlaySettings *s, int y) {
    static const char *const names[] = {"少", "中", "多"};
    lines_icon(c, y, 3 + 2 * (int)s->lyrics.lines);
    label(c, "歌词行数", 188, y, 30, true, INK);
    segments(c, y, names, s->lyrics.lines);
}

static void stepper(cairo_t *c, int y, const char *value, bool less, bool more) {
    delay_button(c, DELAY_X-DELAY_STEP, y, false, less);
    delay_button(c, DELAY_X+DELAY_STEP, y, true, more);
    color(c, INK);
    carplay_label(c, value, DELAY_X, y, 26, true);
}

static void draw_lyrics_size(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_label(c, "字", -7, 2, 30, true);
    carplay_label(c, "字", 15, 8, 17, true);
    cairo_restore(c);
    label(c, "歌词字号", 188, y, 30, true, INK);
    char value[24];
    snprintf(value, sizeof value, "%u%%", s->lyrics.size);
    stepper(c, y, value, s->lyrics.size > ALLPLAY_LYRICS_MIN_SIZE, s->lyrics.size < ALLPLAY_LYRICS_MAX_SIZE);
}

static void draw_lyrics_shade(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_arc(c, 0, 0, 17, 0, tau);
    cairo_stroke(c);
    cairo_arc(c, 0, 0, 17, -tau/4, tau/4);
    cairo_fill(c);
    cairo_restore(c);
    label(c, "背景深浅", 188, y, 30, true, INK);
    char value[24];
    snprintf(value, sizeof value, "%u%%", 10 * s->lyrics.shade);
    stepper(c, y, value, s->lyrics.shade > 0, s->lyrics.shade < ALLPLAY_LYRICS_MAX_SHADE);
}

static void sample_rect(cairo_t *c, double x, double y, double w, double h, double radius, unsigned rgb) {
    color(c, rgb);
    carplay_rounded(c, x + w/2, y + h/2, w, h, radius);
    cairo_fill(c);
}

// A stand-in for the phone's player, with everything where the real one has it.
static void sample_player(cairo_t *c, bool full, int w, int h) {
    cairo_pattern_t *back = cairo_pattern_create_linear(0, 0, w, h);
    cairo_pattern_add_color_stop_rgb(back, 0, .30, .40, .48);
    cairo_pattern_add_color_stop_rgb(back, 1, .16, .24, .29);
    cairo_set_source(c, back);
    cairo_paint(c);
    cairo_pattern_destroy(back);
    const PageBox b = full ? page_cover_full : page_cover_narrow;
    const double x = b.x*w, y = b.y*h, side = b.w*w, tall = b.h*h;
    sample_rect(c, x, y, side, tall, 14, 0xe8a25c);
    cairo_save(c);
    carplay_rounded(c, x + side/2, y + tall/2, side, tall, 14);
    cairo_clip(c);
    disc(c, x + side*.66, y + tall*.34, side*.2, 0xfff1d6);
    disc(c, x + side*.2, y + tall*1.1, side*.5, 0xa4512f);
    disc(c, x + side*.85, y + tall*1.15, side*.48, 0x7c3a2c);
    cairo_restore(c);
    const double middle = full ? .353*w : .545*w, title = full ? .265*h : .563*h;
    color(c, 0xffffff);
    carplay_label(c, "歌名", middle, title, full ? 40 : 36, true);
    carplay_label(c, "歌手", middle, title + 46, full ? 30 : 26, false);
    const double keys = full ? .49*h : .757*h, reach = full ? .195*w : .285*w;
    for (int i = -1; i < 2; ++i) {
        const double at = middle + i*reach;
        if (!i) {
            sample_rect(c, at - 19, keys - 26, 13, 52, 3, 0xffffff);
            sample_rect(c, at + 6, keys - 26, 13, 52, 3, 0xffffff);
            continue;
        }
        for (int k = 0; k < 2; ++k) {
            const double edge = at + i*(k*30 - 30);
            cairo_move_to(c, edge, keys - 20);
            cairo_line_to(c, edge + i*30, keys);
            cairo_line_to(c, edge, keys + 20);
            cairo_close_path(c);
        }
        cairo_fill(c);
    }
    const double left = full ? .118*w : .206*w, length = full ? .466*w : .678*w, bar = full ? .665*h : .842*h;
    sample_rect(c, left, bar - 6, length, 12, 6, 0x7d8b93);
    sample_rect(c, left, bar - 6, length*.4, 12, 6, 0xffffff);
}

// A light map with a route and the card of the navigation.
static void sample_map(cairo_t *c, bool full, int w, int h) {
    static const double roads[][4] = {{0, .62, 1, .5}, {.1, 1, .42, 0}, {.58, 1, .5, 0}, {0, .25, 1, .15}, {.75, 1, .95, 0}};
    color(c, 0xe6ebe4);
    cairo_paint(c);
    color(c, 0xffffff);
    cairo_set_line_width(c, 26);
    for (size_t i = 0; i < sizeof roads / sizeof *roads; ++i) {
        cairo_move_to(c, roads[i][0]*w, roads[i][1]*h);
        cairo_line_to(c, roads[i][2]*w, roads[i][3]*h);
    }
    cairo_stroke(c);
    color(c, 0x2f7df6);
    cairo_set_line_width(c, 20);
    cairo_move_to(c, .58*w, h);
    cairo_line_to(c, .541*w, .553*h);
    cairo_line_to(c, w, .5*h);
    cairo_stroke(c);
    disc(c, .56*w, .77*h, 24, 0x2f7df6);
    sample_rect(c, .065*w + (full ? 0 : .03*w), .03*h, full ? .3*w : .45*w, .16*h, 22, 0x1f4f9c);
}

// The choices below act on this preview. It has the shape of the current view
// and shows the lyrics as they are drawn there: on the player and on the map.
static void draw_lyrics_sample(cairo_t *c, const AllPlaySettings *s, int y) {
    static const LyricsText text = {ALLPLAY_LYRICS_TIMED, "", {"前面第五句", "前面第四句", "前面第三句", "前面第二句",
                                    "上一句歌词", "这一句正在唱", "下一句歌词", "后面第二句", "后面第三句", "后面第四句", "后面第五句"}};
    const bool full = s->layout_flags & ALLPLAY_WIDE;
    const int w = full ? 1920 : 1180, h = full ? 1040 : 1020;
    const unsigned map = full ? s->lyrics.full : s->lyrics.narrow, player = s->lyrics.player;
    const unsigned places[] = {player == ALLPLAY_LYRICS_NOT_PLAYER ? ALLPLAY_LYRICS_ON_COVER : player,
                               map ? map : ALLPLAY_LYRICS_LEFT}; // hidden ones, too
    const double scale = full ? 494. / w : 267. / h;
    const int top = y - ADVANCED_ROW_H/2 + 14;
    for (int i = 0; i < 2; ++i) {
        const double left = PAGE_W/2 + (i ? 8 : -8 - w*scale);
        LyricsStyle style;
        const LyricsArea a = lyrics_layout(&s->lyrics, full, !i, places[i], w, h, h - 8, &style);
        cairo_save(c);
        cairo_translate(c, left, top);
        cairo_scale(c, scale, scale);
        carplay_rounded(c, w/2., h/2., w, h, 50);
        cairo_clip(c);
        (i ? sample_map : sample_player)(c, full, w, h);
        sample_rect(c, 0, 0, 104, h, 0, 0x26323c); // the phone's side bar
        cairo_translate(c, a.x, a.y);
        lyrics_draw(c, &text, a.w, a.h, &style, LYRICS_PANEL | LYRICS_WORDS);
        cairo_restore(c);
        color(c, SECONDARY);
        carplay_label(c, i ? full ? "全屏地图" : "收窄地图" : full ? "全屏播放页" : "收窄播放页",
                      left + w*scale/2, top + 287, 21, false);
    }
}

static void draw_lyrics_delay(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    cairo_arc(c, 0, 0, 18, 0, tau);
    cairo_stroke(c);
    cairo_move_to(c, 0, -10);
    cairo_line_to(c, 0, 0);
    cairo_line_to(c, 8, 5);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "歌词时间", 188, y - 13, 30, true, INK);
    label(c, "歌词快了按加号，慢了按减号", 188, y + 18, 21, false, SECONDARY);
    const int delay = s->lyrics.delay;
    delay_button(c, DELAY_X-DELAY_STEP, y, false, delay > -ALLPLAY_LYRICS_MAX_DELAY);
    delay_button(c, DELAY_X+DELAY_STEP, y, true, delay < ALLPLAY_LYRICS_MAX_DELAY);
    char seconds[24] = "0 秒";
    if (delay) snprintf(seconds, sizeof seconds, "%+.1f 秒", delay / 2.);
    color(c, INK);
    carplay_label(c, seconds, DELAY_X, y, 26, true);
}

static void draw_media_card(cairo_t *c, const AllPlaySettings *s, int y) {
    begin_advanced_icon(c, y);
    carplay_rounded(c, 0, 0, 40, 32, 6);
    cairo_stroke(c);
    carplay_rounded(c, -9, 0, 14, 16, 2);
    cairo_fill(c);
    cairo_set_line_width(c, 2.5);
    cairo_move_to(c, 3, -4);
    cairo_line_to(c, 14, -4);
    cairo_move_to(c, 3, 4);
    cairo_line_to(c, 10, 4);
    cairo_stroke(c);
    cairo_restore(c);
    label(c, "原车媒体卡片", 188, y - 13, 30, true, INK);
    label(c, "显示 CarPlay 歌名和封面，没有 Wi-Fi 和套餐时暂停使用", 188, y + 18, 21, false, SECONDARY);
    draw_switch(c, y, s->media_card);
}

static void draw_tabs(cairo_t *c, const AllPlaySettings *s) {
    static const char *const tabs[TABS] = {"CarPlay 设置", "窗口布局", "音乐", "车机设置"};
    for (int i = 0; i < TABS; ++i) {
        bool active = s->tab == i;
        int cx = MARGIN + TAB_W/2 + i * (TAB_W + TAB_GAP);
        color(c, active ? INK : SURFACE);
        carplay_rounded(c, cx, TAB_Y, TAB_W, TAB_H, TAB_H/2);
        cairo_fill(c);
        color(c, active ? SURFACE : SECONDARY);
        carplay_label(c, tabs[i], cx, TAB_Y, 25, true);
    }
}

static void grouped_settings(cairo_t *c, const AllPlaySettings *s) {
    static void (*const rows[ROWS])(cairo_t *, const AllPlaySettings *, int) = {
        [ROW_LYRICS] = draw_lyrics, [ROW_LINES] = draw_lines,
        [ROW_DELAY] = draw_lyrics_delay, [ROW_SIZE] = draw_lyrics_size,
        [ROW_SHADE] = draw_lyrics_shade, [ROW_SAMPLE] = draw_lyrics_sample, [ROW_CARD] = draw_media_card,
        [ROW_SPEED] = draw_speed_hud, [ROW_PLACE] = draw_speed_place, [ROW_VA] = draw_va_block,
        [ROW_SIM] = draw_sim_share, [ROW_GEOFENCE] = draw_geofence, [ROW_STATS] = draw_stats};
    for (int i = 0; i < GROUPS; ++i) {
        const RowGroup *g = &groups[i];
        if (g->tab != s->tab) continue;
        int y = group_top(s, i);
        const int height = group_height(s, g);
        label(c, g->title, MARGIN, y - ADVANCED_HEADER_H/2, 26, true, SECTION);
        color(c, SURFACE);
        carplay_rounded(c, PAGE_W/2, y + height/2, PAGE_W - 2*MARGIN, height, 28);
        cairo_fill(c);
        for (int row = g->first; row < g->end; ++row) {
            if (row > g->first) divider(c, y);
            rows[row](c, s, y + ADVANCED_ROW_H/2);
            y += row_height(s, row);
        }
    }
}

static void window_settings(cairo_t *c, const AllPlaySettings *s) {
    if (!s->native || searching(s)) return;
    int top = WINDOW_TOP, h = WINDOW_ROWS * ADVANCED_ROW_H;
    label(c, "窗口布局", MARGIN, top - ADVANCED_HEADER_H/2, 26, true, SECTION);
    color(c, SURFACE);
    carplay_rounded(c, PAGE_W/2, top + h/2, PAGE_W - 2*MARGIN, h, 28);
    cairo_fill(c);
    draw_status_settings(c, s, top + ADVANCED_ROW_H/2);
    divider(c, top + ADVANCED_ROW_H);
    draw_status_text(c, s, top + 3*ADVANCED_ROW_H/2);
    divider(c, top + 2*ADVANCED_ROW_H);
    draw_fixed_size(c, s, top + 5*ADVANCED_ROW_H/2);
    divider(c, top + 3*ADVANCED_ROW_H);
    draw_auto_restore(c, s, top + 7*ADVANCED_ROW_H/2);
    divider(c, top + 4*ADVANCED_ROW_H);
    draw_restore_delay(c, s, top + 9*ADVANCED_ROW_H/2);
}

static void devices(cairo_t *c, const AllPlaySettings *s) {
    const PairedDevices *list = visible_devices(s);
    bool scan = searching(s);
    bool failed = scan && !s->search.wait_until && !list->ready && !list->count;
    bool waiting = scan && !failed && (s->search.requested[0] || (!list->ready && list->count));
    label(c, scan ? "搜索新手机" : "已配对的设备", MARGIN, DEVICES_Y, 26, true, SECTION);
    const char *hint = s->notice;
    if (scan) {
        if (!hint) hint = waiting ? "等待 iPhone 确认" : failed ? "请返回后重试" : "搜索最长约 90 秒";
        button(c, SEARCH_X, DEVICES_Y, SEARCH_W, 60, waiting || failed ? "返回列表" : "取消搜索",
               SUBTLE, INK, true);
        color(c, SECONDARY);
        carplay_label(c, waiting ? "请在 iPhone 上确认配对并允许 CarPlay。返回列表不会取消已发起的配对。" :
                      "让 iPhone 停留在「设置 → 蓝牙」页面。在车机上点「配对」，不要在手机上点车机。",
                      PAGE_W/2, PAGE_H-40, 22, false);
    } else {
        if (can_discover(s))
            button(c, SEARCH_X, DEVICES_Y, SEARCH_W, 60, "配对新手机", 0x117440, SURFACE, true);
        if (!hint && list->count && (!s->bluetooth.on || !s->hotspot.on))
            hint = "请打开蓝牙和热点后连接";
        else if (!hint && list->count && !list->ready)
            hint = "当前无法发起新连接";
    }
    if (hint) label(c, hint, 258, DEVICES_Y, 22, false, SECONDARY);
    if (pages(s) > 1) {
        char index[48];
        snprintf(index, sizeof index, "%zu / %zu", s->page + 1, pages(s));
        arrow(c, PREVIOUS_X, DEVICES_Y, -12, s->page > 0);
        arrow(c, NEXT_X, DEVICES_Y, 12, s->page + 1 < pages(s));
        color(c, SECONDARY);
        carplay_label(c, index, (PREVIOUS_X + NEXT_X)/2, DEVICES_Y, 22, false);
    }
    size_t first = s->page * SETTINGS_ROWS;
    int rows = device_rows(s);
    int center = PAGE_W/2, y = LIST_Y + rows * DEVICE_ROW_H/2;
    color(c, SURFACE);
    carplay_rounded(c, center, y, PAGE_W - 2*MARGIN, rows * DEVICE_ROW_H, 28);
    cairo_fill(c);
    if (!list->count) {
        disc(c, center, y-34, 58, PAGE_BG);
        phone(c, center, y-34, 1.5);
        color(c, SECTION);
        const char *title = s->devices_available ? "暂无已配对设备" : "暂时无法读取设备列表";
        const char *detail = can_discover(s) ? "点击「配对新手机」开始搜索" :
                             "请确认 CarPlay 蓝牙已开启，稍后重试";
        if (scan) {
            title = failed ? (s->search.requested[0] ? "配对未成功" : "无法开始搜索") :
                    s->search.wait_until ? "正在启动搜索" : "正在搜索附近的手机";
            detail = failed ? "请返回列表后重新搜索" : "找到手机后，请核对设备名称和地址尾号";
        }
        carplay_label(c, title, center, y+53, 27, false);
        color(c, SECONDARY);
        carplay_label(c, detail, center, y+101, 22, false);
        return;
    }
    for (int i = 0; i < rows; ++i) {
        int top = LIST_Y + i * DEVICE_ROW_H;
        if (i) divider(c, top);
        device_row(c, s, &list->items[first + i], top + DEVICE_ROW_H/2);
    }
}

void settings_draw(cairo_t *c, const AllPlaySettings *s, int w, int h) {
    cairo_set_line_cap(c, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(c, CAIRO_LINE_JOIN_ROUND);
    if (!s->open) {
        cairo_set_operator(c, CAIRO_OPERATOR_CLEAR);
        cairo_paint(c);
        cairo_set_operator(c, CAIRO_OPERATOR_OVER);
        if (s->status_page) {
            toolbar(c, s);
            return;
        }
        // The dock is part of the phone image. Shadow only the glyphs
        // so the video stays visible through the rest of each touch area.
        cairo_push_group(c);
        toolbar(c, s);
        cairo_pattern_t *glyphs = cairo_pop_group(c);
        cairo_save(c);
        cairo_translate(c, 0, 1.5);
        cairo_set_source_rgba(c, 0, 0, 0, .48);
        cairo_mask(c, glyphs);
        cairo_restore(c);
        cairo_set_source(c, glyphs);
        cairo_paint(c);
        cairo_pattern_destroy(glyphs);
        return;
    }
    color(c, PAGE_BG);
    cairo_paint(c);
    double scale = page_scale(w, h);
    cairo_translate(c, (w - PAGE_W*scale)/2, (h - PAGE_H*scale)/2);
    cairo_scale(c, scale, scale);
    disc(c, BACK_X, BACK_Y, 36, SURFACE);
    arrow(c, BACK_X - 1, BACK_Y, -12, true);
    label(c, "AllPlay 设置", 146, BACK_Y, 38, true, INK);
    label(c, "版本 " ALLPLAY_VERSION, 420, BACK_Y, 20, false, MUTED);
    draw_tabs(c, s);
    // Keep navigation, tabs and confirmation fixed while the list moves beneath.
    double body = (h / scale + PAGE_H) / 2 - CONTENT_TOP;
    cairo_save(c);
    cairo_rectangle(c, 0, CONTENT_TOP, PAGE_W, body);
    cairo_clip(c);
    cairo_translate(c, 0, -s->scroll_y / scale);
    if (s->tab == 0) {
        cairo_translate(c, 0, CONTENT_SHIFT);
        label(c, "无线连接", MARGIN, 143, 26, true, SECTION);
        if (s->mfi_missing)
            label(c, "缺少 MFi 认证，请将 identity.pk8 和 certificate.p7b 放入 identity/ 目录",
                  204, 143, 22, false, FAILED);
        color(c, SURFACE);
        carplay_rounded(c, PAGE_W/2, FIRST_Y + ROW_H/2, PAGE_W - 2*MARGIN, 2*ROW_H, 28);
        cairo_fill(c);
        divider(c, FIRST_Y + ROW_H/2);
        wireless_row(c, true, s);
        wireless_row(c, false, s);
        devices(c, s);
    } else if (s->tab == 1) {
        window_settings(c, s);
    } else if (!searching(s)) {
        grouped_settings(c, s);
    }
    cairo_restore(c);
    int limit = scroll_limit(s, w, h);
    if (limit) {
        double track = body - 32;
        double thumb = track * body / (body + limit / scale);
        double top = HEADER_H + 16 + (track - thumb) * s->scroll_y / limit;
        color(c, 0xc7c9cd);
        carplay_rounded(c, PAGE_W - MARGIN/2, top + thumb/2, 6, thumb, 3);
        cairo_fill(c);
    }
    const PairedDevice *d = confirmation(s);
    if (d) confirm_forget(c, d);
}
