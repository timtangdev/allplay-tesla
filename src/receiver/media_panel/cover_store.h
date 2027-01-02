#pragma once

// From taylorosie13/allplay-tesla (MIT).

#include "media_panel_compat.h"

#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace allplay::media_panel {

// Recent cover images, named by their content. QtCar keeps every image on disk under its URL, across
// restarts of both sides, so a name must never stand for two different pictures.
class CoverStore {
public:
    explicit CoverStore(const Bytes& placeholder);

    std::string put(const Bytes& image); // returns the name
    std::shared_ptr<const Bytes> get(const std::string& name) const; // null = unknown
    const std::string& placeholder() const { return placeholder_.first; }

private:
    using Entry = std::pair<std::string, std::shared_ptr<const Bytes>>;

    const Entry placeholder_;
    mutable std::mutex mu_;
    std::deque<Entry> recent_; // newest last
};

} // namespace allplay::media_panel
