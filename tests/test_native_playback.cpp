// Run only under dbus-run-session, with the system bus mapped to this private bus.
#include "native_playback.h"
#include <cassert>
#include <cstdlib>
#include <cstring>

using namespace allplay;
using namespace std::chrono_literals;

static void expectPause(DBusConnection *host) {
    const auto end = std::chrono::steady_clock::now() + 1s;
    while (true) {
        assert(std::chrono::steady_clock::now() < end);
        assert(dbus_connection_read_write(host, 5));
        auto *msg = dbus_connection_pop_message(host);
        if (!msg) continue;
        if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
            dbus_message_unref(msg);
            continue;
        }
        assert(dbus_message_is_method_call(msg, "com.tesla.CarAssistMedia", "mediaControl"));
        assert(dbus_message_has_path(msg, "/CarAssistMedia"));
        assert(dbus_message_has_signature(msg, "sa{sv}"));
        assert(!dbus_message_get_auto_start(msg));
        DBusMessageIter args, dict, entry, value;
        const char *text = nullptr;
        assert(dbus_message_iter_init(msg, &args));
        dbus_message_iter_get_basic(&args, &text);
        assert(!std::strcmp(text, "{}"));
        assert(dbus_message_iter_next(&args));
        dbus_message_iter_recurse(&args, &dict);
        dbus_message_iter_recurse(&dict, &entry);
        dbus_message_iter_get_basic(&entry, &text);
        assert(!std::strcmp(text, "action"));
        assert(dbus_message_iter_next(&entry));
        dbus_message_iter_recurse(&entry, &value);
        assert(dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING);
        dbus_message_iter_get_basic(&value, &text);
        assert(!std::strcmp(text, "pause"));
        assert(!dbus_message_iter_next(&dict));
        auto *reply = dbus_message_new_method_return(msg);
        dbus_int32_t result = 0;
        assert(dbus_message_append_args(reply, DBUS_TYPE_INT32, &result, DBUS_TYPE_INVALID));
        assert(dbus_connection_send(host, reply, nullptr));
        dbus_connection_flush(host);
        dbus_message_unref(reply);
        dbus_message_unref(msg);
        return;
    }
}

int main() {
    const char *address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    assert(address && setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1) == 0);
    assert(dbus_threads_init_default());
    DBusConnection *host = dbus_bus_get_private(DBUS_BUS_SESSION, nullptr);
    assert(host && dbus_bus_request_name(host, "com.tesla.CarAssistMedia",
        DBUS_NAME_FLAG_DO_NOT_QUEUE, nullptr) == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER);
    PlaybackQuery query;
    auto sample = [&](const char *text, bool valid, NativePlayback expected) {
        query.start();
        const auto end = std::chrono::steady_clock::now() + 1s;
        for (;;) {
            assert(std::chrono::steady_clock::now() < end);
            assert(dbus_connection_read_write(host, 5));
            auto *message = dbus_connection_pop_message(host);
            if (!message) continue;
            if (!dbus_message_is_method_call(message, "com.tesla.LocalDataValue", "DataGetValueRequest")) {
                dbus_message_unref(message);
                continue;
            }
            assert(dbus_message_has_path(message, "/LocalDataValue"));
            const char *key = nullptr;
            assert(dbus_message_get_args(message, nullptr, DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID));
            assert(std::strcmp(key, "GUI_mediaPlaybackStatus") == 0);
            auto *reply = dbus_message_new_method_return(message);
            dbus_bool_t ok = valid;
            assert(dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN, &ok,
                                           DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID));
            assert(dbus_connection_send(host, reply, nullptr));
            dbus_connection_flush(host);
            dbus_message_unref(reply);
            dbus_message_unref(message);
            break;
        }
        while (!query.poll()) std::this_thread::sleep_for(1ms);
        assert(query.poll() == expected);
    };
    sample("Paused", true, NativePlayback::Stopped);
    assert(!query.requestPause());
    sample("Playing", true, NativePlayback::Playing);
    assert(query.requestPause());
    assert(!query.requestPause());
    expectPause(host);
    assert(!query.requestPause());
    // A successful method return is not itself a stopped observation.
    sample("Playing", true, NativePlayback::Playing);
    sample("Paused", true, NativePlayback::Stopped);
    assert(!query.requestPause());
    sample("Playing", false, NativePlayback::Unknown);
    assert(!query.requestPause());
    sample("<invalid>", true, NativePlayback::Unknown);
    assert(!query.requestPause());
    sample("Playing", true, NativePlayback::Playing);
    std::this_thread::sleep_for(160ms);
    assert(query.poll() == NativePlayback::Unknown);
    assert(!query.requestPause());
    dbus_connection_close(host);
    dbus_connection_unref(host);
}
