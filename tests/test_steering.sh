#!/bin/sh
# Run after building the local test_allplay_native.sh Docker image. QT4_MOC
# is the Linux x86-64 Qt 4.8.7 moc executable from libqt4-dev-bin.
# Tests against the libQtCore of a firmware payload, or of Debian's
# libqtcore4 4.8.7 when QT4_CORE names the directory of libQtCore.so.4.
set -eu
project=$(cd "$(dirname "$0")/.." && pwd -P)
: "${QT4_INCLUDE:?Set QT4_INCLUDE to the Qt 4.8 include directory}"
: "${QT4_MOC:?Set QT4_MOC to the Linux Qt 4.8 moc executable}"
headers=$(cd "$QT4_INCLUDE" && pwd -P)
if [ -n "${QT4_CORE:-}" ]; then
    lib=$(cd "$QT4_CORE" && pwd -P)
    set -- -v "$lib:/qtcore:ro"
else
    fw=$(cd "${QTCAR_PAYLOAD:-$project/qtcar_remote_bundle/payload}" && pwd -P)
    lib=$fw/usr/lib64
    set -- -v "$fw:/firmware:ro"
fi
test -x "$QT4_MOC" && test -r "$headers/QtCore/QObject" && test -r "$lib/libQtCore.so.4" || exit 2
docker run --rm --platform linux/amd64 --network none \
    -v "$project:/src:ro" -v "$headers:/headers:ro" -v "$QT4_MOC:/moc:ro" \
    "$@" -w /tmp local/allplay-tesla:native sh -eu -c '
        set -- $(/src/scripts/build.sh --list-layout)
        /moc -i -I/headers /src/tests/test_steering.cpp -o test_steering.moc
        if [ -d /firmware ]; then core=/firmware/usr/lib64; else core=/qtcore; fi
        c++ -std=c++17 -fPIC -Wall -Wextra -Wpedantic -Werror -I/tmp \
            -isystem /headers -isystem /headers/QtCore \
            "$@" -I/src/src/plugin -I/src/src/common \
            /src/src/plugin/steering_controls.cpp /src/tests/test_steering.cpp /src/src/plugin/qtcar_inputs.cpp \
            /src/src/common/vehicle_link.cpp /src/src/common/vehicle_bus.cpp -DALLPLAY_INPUTS_TEST=1 -o test_steering \
            $(pkg-config --cflags --libs dbus-1) -lcrypto -pthread \
            -Wl,--allow-shlib-undefined -L$core -l:libQtCore.so.4
        if [ -d /firmware ]; then
            libs=/firmware/lib:/firmware/usr/lib:/firmware/usr/lib64:/lib/x86_64-linux-gnu
            dbus-run-session -- /firmware/lib/ld-linux-x86-64.so.2 --inhibit-cache --library-path "$libs" ./test_steering
        else
            LD_LIBRARY_PATH=/qtcore dbus-run-session -- ./test_steering
        fi
    '
