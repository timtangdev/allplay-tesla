#pragma once
#include "steering_controls.h"
#include <dbus/dbus.h>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

// From leeyxq/allplay-tesla (2d959fc, MIT).
namespace allplay {
inline NativePlayback playbackStatus(std::string_view text) {
    if (text == "Playing") return NativePlayback::Playing;
    if (text == "Paused" || text == "Stopped") return NativePlayback::Stopped;
    return NativePlayback::Unknown;
}

// QtCar serves this request itself. Never wait for a bus reply on its GUI
// thread. Each result belongs to one request, not to a cached player state.
class PlaybackQuery {
    using Clock = std::chrono::steady_clock;
    std::mutex mutex;
    std::condition_variable changed;
    bool stop = false, pausePending = false;
    unsigned requested = 0, completed = 0, lastPause = 0;
    static constexpr auto maxAge = std::chrono::milliseconds(140);
    Clock::time_point issued{};
    NativePlayback result = NativePlayback::Unknown;
    std::thread worker;

    static NativePlayback read(DBusConnection *bus) {
        auto *msg = dbus_message_new_method_call("com.tesla.CarAssistMedia", "/LocalDataValue",
            "com.tesla.LocalDataValue", "DataGetValueRequest");
        if (!msg) return NativePlayback::Unknown;
        dbus_message_set_auto_start(msg, false);
        const char *key = "GUI_mediaPlaybackStatus";
        auto *reply = dbus_message_append_args(msg, DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID)
            ? dbus_connection_send_with_reply_and_block(bus, msg, 100, nullptr) : nullptr;
        dbus_message_unref(msg);
        if (!reply) return NativePlayback::Unknown;
        dbus_bool_t valid = false;
        const char *value = nullptr;
        auto state = NativePlayback::Unknown;
        if (dbus_message_get_args(reply, nullptr, DBUS_TYPE_BOOLEAN, &valid,
                                  DBUS_TYPE_STRING, &value, DBUS_TYPE_INVALID) && valid && value)
            state = playbackStatus(value);
        dbus_message_unref(reply);
        return state;
    }

    // CarAssistMedia.mediaControl("{}", {"action": <"pause">}). The action
    // is fixed: an already paused player must never be restarted.
    static bool appendPause(DBusMessage *msg) {
        const char *context = "{}", *key = "action", *action = "pause";
        DBusMessageIter args, dict, entry, value;
        dbus_message_iter_init_append(msg, &args);
        return dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &context) &&
            dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &dict) &&
            dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry) &&
            dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key) &&
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &value) &&
            dbus_message_iter_append_basic(&value, DBUS_TYPE_STRING, &action) &&
            dbus_message_iter_close_container(&entry, &value) &&
            dbus_message_iter_close_container(&dict, &entry) &&
            dbus_message_iter_close_container(&args, &dict);
    }

    static void pauseNative(DBusConnection *bus) {
        auto *msg = dbus_message_new_method_call("com.tesla.CarAssistMedia", "/CarAssistMedia",
            "com.tesla.CarAssistMedia", "mediaControl");
        if (!msg) return;
        dbus_message_set_auto_start(msg, false);
        auto *reply = appendPause(msg)
            ? dbus_connection_send_with_reply_and_block(bus, msg, 100, nullptr) : nullptr;
        dbus_message_unref(msg);
        // A reply (even a success code) is not proof that audio has stopped.
        // The next independent status sample confirms the transition.
        std::fprintf(stderr, "AllPlay music mediaControl pause reply=%d\n", int(reply != nullptr));
        if (reply) dbus_message_unref(reply);
    }

    void run() {
        DBusConnection *bus = nullptr;
        std::unique_lock<std::mutex> lock(mutex);
        while (true) {
            changed.wait(lock, [&]{return stop || pausePending || requested != completed;});
            if (stop) break;
            if (pausePending) {
                pausePending = false;
                if (bus && lastPause == requested && Clock::now() - issued <= maxAge) {
                    lock.unlock();
                    pauseNative(bus);
                    lock.lock();
                }
                continue;
            }
            const auto id = requested;
            lock.unlock();
            if (!bus) {
                bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, nullptr);
                if (bus) dbus_connection_set_exit_on_disconnect(bus, false);
            }
            const auto state = bus ? read(bus) : NativePlayback::Unknown;
            if (bus && !dbus_connection_get_is_connected(bus)) {
                dbus_connection_unref(bus);
                bus = nullptr;
            }
            lock.lock();
            result = state;
            completed = id;
        }
        lock.unlock();
        if (bus) {
            dbus_connection_close(bus);
            dbus_connection_unref(bus);
        }
    }
public:
    ~PlaybackQuery() {
        { std::lock_guard<std::mutex> lock(mutex); stop = true; }
        changed.notify_one();
        if (worker.joinable()) worker.join();
    }
    void start() {
        std::lock_guard<std::mutex> lock(mutex);
        if (!worker.joinable()) worker = std::thread(&PlaybackQuery::run, this);
        issued = Clock::now();
        ++requested;
        changed.notify_one();
    }
    std::optional<NativePlayback> poll() {
        std::lock_guard<std::mutex> lock(mutex);
        if (Clock::now() - issued > maxAge) return NativePlayback::Unknown;
        if (requested != completed) return {};
        return result;
    }
    bool requestPause() {
        std::lock_guard<std::mutex> lock(mutex);
        if (completed != requested || result != NativePlayback::Playing ||
            lastPause == requested || Clock::now() - issued > maxAge) return false;
        lastPause = requested;
        pausePending = true;
        changed.notify_one();
        return true;
    }
    void cancelPause() {
        std::lock_guard<std::mutex> lock(mutex);
        pausePending = false;
    }
};
}
