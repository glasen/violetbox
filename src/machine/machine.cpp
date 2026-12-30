// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include "machine/machine.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>

#include "core/log.h"
#include "devices/z85230.h"

namespace vb {

void Machine::fit_cdrom_drive(std::vector<std::string> discs) {
    for (const auto& path : discs)
        if (!std::ifstream(path, std::ios::binary)) throw std::runtime_error("cannot open " + path);
    discs_ = std::move(discs);
    cdrom_ = std::make_unique<ScsiDisk>(ScsiDisk::Kind::CdRom, discs_.empty() ? std::string() : discs_.front());
    if (!discs_.empty()) {
        if (!cdrom_->ok()) throw std::runtime_error("cannot open " + discs_.front());
        disc_loaded_ = true;
        VB_LOG(Info, "machine", "CD-ROM: %s (%llu blocks)", discs_.front().c_str(),
               static_cast<unsigned long long>(cdrom_->blocks()));
    }
    cdrom_->set_eject_callback([this] { next_disc(); });
}

void Machine::request_next_disc() {
    disc_change_.store(true, std::memory_order_release);
    cpu().request_stop();
}

// Guest eject (or the host's "next disc"): the next disc of the set goes in,
// after the last the first again. With no set the drive stays empty.
void Machine::next_disc() {
    if (!cdrom_) return;
    if (discs_.empty()) {
        cdrom_->eject();
        disc_loaded_ = false;
        return;
    }
    select_disc((disc_ + (disc_loaded_ ? 1 : 0)) % discs_.size());
}

bool Machine::eject_disc() {
    if (!cdrom_ || cdrom_->removal_prevented()) return false;
    cdrom_->eject();
    disc_loaded_ = false;
    VB_LOG(Info, "machine", "CD-ROM: ejected");
    return true;
}

void Machine::force_eject_disc() {
    if (!cdrom_) return;
    cdrom_->eject();
    disc_loaded_ = false;
    VB_LOG(Info, "machine", "CD-ROM: ejected (forced)");
}

bool Machine::select_disc(std::size_t index) {
    if (!cdrom_ || index >= discs_.size()) return false;
    disc_ = index;
    const std::string& path = discs_[disc_];
    disc_loaded_ = cdrom_->change_medium(path);
    if (disc_loaded_)
        VB_LOG(Info, "machine", "CD-ROM: %s (%llu blocks)", path.c_str(), static_cast<unsigned long long>(cdrom_->blocks()));
    else
        VB_LOG(Warn, "machine", "CD-ROM: cannot open %s, drive empty", path.c_str());
    return disc_loaded_;
}

bool Machine::insert_disc(const std::string& path) {
    if (!cdrom_) return false;
    auto it = std::find(discs_.begin(), discs_.end(), path);
    if (it == discs_.end()) it = discs_.insert(discs_.end(), path);
    return select_disc(static_cast<std::size_t>(it - discs_.begin()));
}

void Machine::serial_input(unsigned channel, u8 byte) {
    std::lock_guard<std::mutex> lock(serial_mutex_);
    serial_in_.emplace_back(channel, byte);
    serial_pending_.store(true, std::memory_order_release);
}

std::optional<u8> Machine::take_serial(unsigned channel) {
    std::lock_guard<std::mutex> lock(serial_mutex_);
    const auto it = std::find_if(serial_in_.begin(), serial_in_.end(), [&](const auto& e) { return e.first == channel; });
    if (it == serial_in_.end()) return std::nullopt;
    const u8 byte = it->second;
    serial_in_.erase(it);
    if (serial_in_.empty()) serial_pending_.store(false, std::memory_order_release);
    return byte;
}

bool Machine::feed_serial(Z85230& scc, unsigned swap) {
    std::lock_guard<std::mutex> lock(serial_mutex_);
    bool fed[2] = {false, false};
    for (auto it = serial_in_.begin(); it != serial_in_.end();) {
        const unsigned ch = (it->first ^ swap) & 1;
        if (!fed[ch] && scc.rx_enabled(ch) && !scc.rx_ready(ch)) {
            scc.receive(ch, it->second);
            it = serial_in_.erase(it);
        } else {
            ++it;
        }
        fed[ch] = true;  // keep per-channel order
    }
    if (!serial_in_.empty()) return true;
    serial_pending_.store(false, std::memory_order_release);
    return false;
}

}  // namespace vb
