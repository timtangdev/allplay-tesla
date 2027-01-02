#include "cover_store.h"

#include <algorithm>
#include <cstdio>
#include <openssl/sha.h>

namespace allplay::media_panel {

namespace {
constexpr size_t kKeep = 8;

std::string name_of(const Bytes& image) {
    uint8_t sha[SHA256_DIGEST_LENGTH];
    SHA256(image.data(), image.size(), sha);
    char hex[33];
    for (int i = 0; i < 16; ++i) std::snprintf(hex + 2 * i, 3, "%02x", sha[i]);
    return std::string(hex) + ".jpg";
}
} // namespace

CoverStore::CoverStore(const Bytes& placeholder)
    : placeholder_(name_of(placeholder), std::make_shared<const Bytes>(placeholder)) {}

std::string CoverStore::put(const Bytes& image) {
    std::string name = name_of(image);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = std::find_if(recent_.begin(), recent_.end(), [&](const Entry& e) { return e.first == name; });
    if (it != recent_.end()) {
        std::rotate(it, it + 1, recent_.end());
        return name;
    }
    recent_.emplace_back(name, std::make_shared<const Bytes>(image));
    if (recent_.size() > kKeep) recent_.pop_front();
    return name;
}

std::shared_ptr<const Bytes> CoverStore::get(const std::string& name) const {
    if (name == placeholder_.first) return placeholder_.second;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& e : recent_) {
        if (e.first == name) return e.second;
    }
    return nullptr;
}

} // namespace allplay::media_panel
