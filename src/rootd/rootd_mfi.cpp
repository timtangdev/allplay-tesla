#include "rootd_mfi.h"
#include "mfi_channel.h"
#include "mfi_device.h"

#include <chrono>
#include <cstdio>
#include <thread>

namespace {
std::unique_ptr<RootdMfiIdentity> selected;
}

void rootd_mfi_select(const char *directory) {
    bool hardware = false;
    // After a restart the chip sometimes does not answer at once.
    for (int attempt = 0; attempt < 6 && !selected; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(400));
        try {
            selected = allplay::selectMfiIdentity(allplay::openVehicleMfiBus(), directory, hardware);
        } catch (...) {
            selected.reset();
        }
    }
    std::fprintf(stderr, "allplay-rootd: MFi source=%s\n",
                 !selected ? "unavailable" : hardware ? "chip" : "files");
}

bool rootd_mfi_missing() { return !selected; }

bool rootd_mfi_start(gid_t group) {
    return !selected || allplay::startMfiChannel(group, *selected);
}

const RootdMfiIdentity *rootd_mfi_identity() { return selected.get(); }

void rootd_mfi_stop() { allplay::stopMfiChannel(); }
