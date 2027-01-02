#pragma once

// X11 root properties on the same display as AllPlayView. All are CARDINAL,
// format 32. The viewer requests an action, QtCar publishes the actual result.
#define ALLPLAY_REQUEST_ATOM "_ALLPLAY_REQUEST_V1"  // pending actions, in order
#define ALLPLAY_LAYOUT_ATOM  "_ALLPLAY_LAYOUT_V1"   // [width, height, flags]
// The viewer relays the confirmed OTA switch, never a pending request.
#define ALLPLAY_OTA_ATOM "_ALLPLAY_OTA_V1"  // [viewer XID, enabled, boot seconds]
#define ALLPLAY_OTA_STATUS_ATOM "_ALLPLAY_OTA_STATUS_V1" // [source, icon, mandatory, button, prompt]
enum { ALLPLAY_OTA_UNKNOWN, ALLPLAY_OTA_OFF, ALLPLAY_OTA_ROOTD, ALLPLAY_OTA_VIEWER };
enum { ALLPLAY_OTA_NATIVE, ALLPLAY_OTA_MISSING, ALLPLAY_OTA_HIDDEN, ALLPLAY_OTA_VISIBLE };
// These preferences survive either process restarting on this display.
#define ALLPLAY_LAST_LAYOUT_ATOM "_ALLPLAY_LAST_LAYOUT_V1" // 1 right, 2 full
#define ALLPLAY_RESTORE_ATOM "_ALLPLAY_RESTORE_V1" // [auto restore on entry, delay in seconds]
#define ALLPLAY_FIXED_SIZE_ATOM "_ALLPLAY_FIXED_SIZE_V1" // [keep manually selected size]
// Viewer-owned preference. One means enable the in-process service-mode
// geofence hook; zero or missing keeps the original QtCar check.
#define ALLPLAY_GEOFENCE_ATOM "_ALLPLAY_GEOFENCE_V1" // [enabled]
enum {
    ALLPLAY_RESTORE_MIN_SECONDS = 1,
    ALLPLAY_RESTORE_MAX_SECONDS = 10,
    ALLPLAY_RESTORE_DEFAULT_SECONDS = 5
};
// The offscreen viewer owns this selection. Only that window receives the
// format-32 ClientMessages [phase | slot bit, local x, local y, width, height].
#define ALLPLAY_TOUCH_ATOM "_ALLPLAY_TOUCH_V1"
// Live vehicle telemetry published by AllPlayView for the viewer's HUD:
// SPEED is CARDINAL/32 km/h (deleted when invalid); TRACK is UTF8_STRING
// with "title\nartist\nart_url" (art_url optional, http(s) only).
#define ALLPLAY_SPEED_ATOM "_ALLPLAY_SPEED_V1"
// Viewer-owned preferences: CARDINAL/32. When the km/h HUD is shown and where.
// Missing means full screen only and on the side bar.
#define ALLPLAY_SPEED_HUD_ATOM "_ALLPLAY_SPEED_HUD_V1"
#define ALLPLAY_SPEED_PLACE_ATOM "_ALLPLAY_SPEED_PLACE_V1"
enum { ALLPLAY_SPEED_OFF, ALLPLAY_SPEED_FULL, ALLPLAY_SPEED_ALWAYS, ALLPLAY_SPEED_MODES };
enum { ALLPLAY_SPEED_BAR, ALLPLAY_SPEED_TOP, ALLPLAY_SPEED_MIDDLE, ALLPLAY_SPEED_PLACES };
// Receiver -> viewer: UTF8_STRING of "state", "song · artist" and seven lines,
// separated by \n. The current one is in the middle, or the last one without
// lyrics, below what the phone sent before. Deleted without a song.
#define ALLPLAY_LYRICS_ATOM "_ALLPLAY_LYRICS_V4"
enum {
    ALLPLAY_LYRICS_NONE, ALLPLAY_LYRICS_TIMED,
    ALLPLAY_LYRICS_PHONE,     // only the lines the phone sent so far
    ALLPLAY_LYRICS_SEARCHING, // from here on with the phone's lines, if it sends any
    ALLPLAY_LYRICS_MISSING, ALLPLAY_LYRICS_OFFLINE, ALLPLAY_LYRICS_INSTRUMENTAL,
    ALLPLAY_LYRICS_QUIET,     // nothing found, and that was shown long enough
    ALLPLAY_LYRICS_STATES
};
enum { ALLPLAY_LYRICS_AROUND = 5, ALLPLAY_LYRICS_LINES = 2 * ALLPLAY_LYRICS_AROUND + 1 };
// Viewer-owned preference: CARDINAL/32 [on, place in full screen, place in the
// narrow view, delay in half seconds + ALLPLAY_LYRICS_MAX_DELAY]. Older versions
// wrote 0 and 1 for the places. Missing means on, at the left, without a delay.
// The receiver gets "lyrics on delay".
#define ALLPLAY_LYRICS_SETTINGS_ATOM "_ALLPLAY_LYRICS_SETTINGS_V1"
enum { ALLPLAY_LYRICS_LINE = 600, ALLPLAY_LYRICS_MAX_DELAY = 10 };
// Viewer-owned preference: CARDINAL/32 [size in percent, lines as a choice from
// 0 to 2, background in tenths]. Missing means V1, which had [size, lines in
// full screen, lines in the narrow view] as choices, or else 100 %, the middle
// choice and 6.
#define ALLPLAY_LYRICS_STYLE_ATOM "_ALLPLAY_LYRICS_STYLE_V3"
#define ALLPLAY_LYRICS_STYLE_V1_ATOM "_ALLPLAY_LYRICS_STYLE_V1"
// Viewer-owned preference: CARDINAL/32, where the lyrics go on the phone's player:
// 0 on the cover, 1 on the cover and the free space around it, 3 nowhere.
// Missing and the former 2 mean 0. Set by the same button.
#define ALLPLAY_LYRICS_PLAYER_ATOM "_ALLPLAY_LYRICS_PLAYER_V1"
enum { ALLPLAY_LYRICS_ON_COVER, ALLPLAY_LYRICS_SPREAD, ALLPLAY_LYRICS_NOT_PLAYER = 3, ALLPLAY_LYRICS_PLAYERS };
enum { ALLPLAY_LYRICS_HIDDEN, ALLPLAY_LYRICS_LEFT, ALLPLAY_LYRICS_BOTTOM, ALLPLAY_LYRICS_PLACES };
enum { ALLPLAY_LYRICS_CHOICES = 3, ALLPLAY_LYRICS_MIN_SIZE = 70, ALLPLAY_LYRICS_MAX_SIZE = 140,
       ALLPLAY_LYRICS_SIZE_STEP = 5, ALLPLAY_LYRICS_MAX_SHADE = 10 };
// Viewer-owned preference: CARDINAL/32, 1 shows the phone's song on the car's
// media card, 0 leaves the card alone. Missing means on. The viewer passes it
// to the receiver as "mediacard 1 0".
#define ALLPLAY_MEDIA_CARD_ATOM "_ALLPLAY_MEDIA_CARD_V1"
// Viewer-owned preference: CARDINAL/32, 1 shows the settings entry on the
// CarPlay status bar, 0 hides it. Missing means on, preserving original UI.
#define ALLPLAY_STATUS_SETTINGS_ATOM "_ALLPLAY_STATUS_SETTINGS_V1"
// Viewer-owned preference: CARDINAL/32, 1 shows the "设置" / "全屏" labels
// on the CarPlay status bar, 0 hides the text while keeping the icons.
// Missing means on, preserving original UI.
#define ALLPLAY_STATUS_TEXT_ATOM "_ALLPLAY_STATUS_TEXT_V1"
// Receiver -> viewer: tapping the CarPlay OEM ("Tesla") icon sends requestUI;
// the receiver increments this root CARDINAL so the viewer opens AllPlay settings.
#define ALLPLAY_SETTINGS_REQUEST_ATOM "_ALLPLAY_SETTINGS_REQUEST_V1"
enum {
    ALLPLAY_DOWN = 1, ALLPLAY_MOVE, ALLPLAY_UP, ALLPLAY_CANCEL,
    ALLPLAY_SECOND = 0x100,
    // During a temporary popup only accept taps on the expand button.
    ALLPLAY_EXPAND_ONLY = 0x200
};

enum { ALLPLAY_EXPAND = 1, ALLPLAY_SHRINK };
enum {
    ALLPLAY_CONTROLS = 1, ALLPLAY_CAN_EXPAND = 2, ALLPLAY_WIDE = 4,
    ALLPLAY_MULTITOUCH = 8,
    // The minimized AppWindow is narrow, but the next presentation is wide.
    ALLPLAY_KEEP_WIDE_VIDEO = 16,
    // Toggle on each actual return for a parking or driver warning.
    // The viewer can detect a round trip even if X coalesces
    // both layout updates into one property read. Not a permission flag.
    ALLPLAY_ASSIST_RETURN = 32
};
