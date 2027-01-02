#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace allplay {

// Receives the cover of the current track over the iAP2 file transfer session.
// The phone names the transfer in a now playing update; the setup packet may
// come before or after it. From taylorosie13/allplay-tesla (MIT), as a class of
// its own. A packet is [transfer id][kind] followed by data.
class ArtworkTransfer {
public:
    enum Kind : uint8_t {
        Data = 0x00, Start = 0x01, Cancel = 0x02, Setup = 0x04, Success = 0x05, Failure = 0x06,
        Last = 0x40, First = 0x80, Only = 0xc0
    };
    using Bytes = std::vector<uint8_t>;
    using Reply = std::array<uint8_t, 2>; // transfer id, kind
    static constexpr uint64_t limit = 2 * 1024 * 1024;

    std::vector<Reply> takeReplies() { return std::exchange(replies_, {}); }

    void expect(int id) {
        if (id == expected_) return;
        if (active_) reply(uint8_t(expected_), Cancel);
        drop();
        expected_ = id;
        auto waiting = std::exchange(waiting_, {});
        for (const auto& [other, size] : waiting) {
            if (other == id) begin(size);
            else reply(other, Cancel);
        }
    }

    // The complete JPEG, once its last packet is in.
    Bytes receive(const Bytes& packet) {
        if (packet.size() < 2) return {};
        const uint8_t id = packet[0], kind = packet[1];
        const bool current = active_ && id == expected_;
        if (kind == Cancel || kind == Failure) {
            if (current) drop();
            waiting_.erase(id);
            return {};
        }
        if (kind == Setup) {
            setup(id, packet);
            return {};
        }
        if (!current) {
            reply(id, Cancel);
            return {};
        }
        const bool first = kind == First || kind == Only, last = kind == Last || kind == Only;
        if ((kind != Data && !first && !last) || first != first_ ||
            image_.size() + packet.size() - 2 > size_) {
            drop();
            reply(id, Cancel);
            return {};
        }
        first_ = false;
        image_.insert(image_.end(), packet.begin() + 2, packet.end());
        if (!last) return {};
        auto image = std::move(image_);
        const bool good = image.size() == size_ && image.size() > 3 && image[0] == 0xff && image[1] == 0xd8;
        drop();
        reply(id, good ? Success : Failure);
        return good ? image : Bytes{};
    }

private:
    void reply(uint8_t id, Kind kind) { replies_.push_back({id, kind}); }
    void drop() {
        active_ = false;
        image_ = {};
    }
    void begin(uint64_t size) {
        active_ = first_ = true;
        size_ = size;
        image_ = {};
        image_.reserve(size_t(size));
        reply(uint8_t(expected_), Start);
    }
    void setup(uint8_t id, const Bytes& packet) {
        uint64_t size = 0;
        const bool plain = packet.size() == 10;
        if (plain || packet.size() == 12)
            for (int i = 2; i < 10; ++i) size = size << 8 | packet[i];
        // Type 2 is album artwork. The phone's own transfers start at 128.
        const bool artwork = plain || (packet.size() == 12 && packet[10] == 0 && packet[11] == 2);
        if (id < 128 || !size || size > limit || !artwork) reply(id, Cancel);
        else if (id == expected_) begin(size);
        else if (waiting_.size() < 4) waiting_[id] = size;
        else reply(id, Cancel);
    }

    int expected_ = -1;
    bool active_ = false, first_ = false;
    uint64_t size_ = 0;
    Bytes image_;
    std::map<uint8_t, uint64_t> waiting_; // announced before the now playing update named them
    std::vector<Reply> replies_;
};

} // namespace allplay
