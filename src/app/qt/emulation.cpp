// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/emulation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>


namespace sg::app {

namespace {

constexpr u64 kFrameNs = 1000000000ull / 60;
constexpr double kMouseSeconds = 0.014;  // a little less than a frame; the mouse sends a report every 10 ms

u64 now_ns() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

// Serial port 1 (the console, IRIX's ttyd1) is the SCC's channel B.
constexpr unsigned channel_of(unsigned port) { return port == 0 ? 1 : 0; }

}  // namespace

Emulation::Emulation(Settings settings) : session_(std::move(settings)) {
    qRegisterMetaType<MachineStatus>();
    session_.set_serial_output([this](unsigned ch, u8 byte) {
        if (ch < 2) serial_[ch == 1 ? 0 : 1].append(static_cast<char>(byte));
    });
}

Emulation::~Emulation() { stop(); }

void Emulation::start() {
    thread_ = std::thread([this] { run(); });
}

void Emulation::stop(const std::string& screenshot) {
    if (!thread_.joinable()) return;
    screenshot_ = screenshot;
    {
        std::lock_guard lock(commands_mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void Emulation::post(Command c) {
    {
        std::lock_guard lock(commands_mutex_);
        commands_.push_back(std::move(c));
    }
    wake_.notify_all();
}

// --- What the window asks for ------------------------------------------------

void Emulation::set_settings(const Settings& s) {
    post([this, s](Session& x) {
        const bool other = s.share != x.settings().share || s.share_read_only != x.settings().share_read_only;
        x.set_settings(s);
        std::string error;
        if (other && !x.share(error)) emit failed("The folder is not shared:\n\n" + QString::fromStdString(error));
    });
}

void Emulation::power_on() {
    post([this](Session& s) {
        if (s.on()) return;
        std::string error;
        if (!s.power_on(error)) {
            emit failed("The machine cannot be powered on:\n\n" + QString::fromStdString(error));
            return;
        }
        if (!s.share_error().empty()) emit failed("The folder is not shared:\n\n" + QString::fromStdString(s.share_error()));
        const Settings& set = s.settings();
        if (set.audio || set.audio_in) audio_ = start_audio(*s.machine(), {set.audio, set.audio_in});
        forget_input();
        shown_version_ = ~0ull;
        meter_ns_ = 0;
        light_activity_ = {};
        emit powered_on();
        status_frame(true);
    });
}

void Emulation::switch_off(bool by_itself) {
    if (!session_.on()) return;
    audio_.reset();
    volume_held_.reset();
    session_.power_off();
    show_no_picture();
    status_frame(true);
    emit powered_off(by_itself);
}

void Emulation::power_off() {
    post([this](Session&) { switch_off(false); });
}

void Emulation::press_power_button() {
    post([this](Session& s) {
        if (!s.on()) return;
        if (!s.machine()->has_panel()) {
            emit note("The Onyx has only a key switch: shut the system down (init 0), then use Power Off Now");
            return;
        }
        s.machine()->press_panel(Machine::PanelButton::Power, true);
        emit note("Power button pressed: the system shuts down and powers off");
    });
}

void Emulation::press_volume(bool up) {
    post([this, up](Session& s) {
        if (!s.on() || !s.machine()->has_panel()) return;
        if (volume_held_) s.machine()->press_panel(*volume_held_, false);
        volume_held_ = up ? Machine::PanelButton::VolumeUp : Machine::PanelButton::VolumeDown;
        volume_frames_ = 9;
        s.machine()->press_panel(*volume_held_, true);
    });
}

void Emulation::reset() {
    post([this](Session& s) {
        if (!s.on()) return;
        forget_input();
        s.machine()->reset();
    });
}

void Emulation::set_turbo(bool on) {
    post([this, on](Session& s) {
        s.set_turbo(on);
        emit note(on ? "Turbo on: maximum speed, fast disk and network" : "Turbo off: back to the set timing");
        status_frame(true);
    });
}

void Emulation::eject(bool force) {
    post([this, force](Session& s) {
        auto* m = s.machine();
        if (!m || !m->has_cdrom_drive()) return;
        if (m->disc_in_drive() < 0) {
            emit note("The CD-ROM drive is empty");
        } else if (force) {
            m->force_eject_disc();
            emit note("Disc ejected");
        } else {
            emit note(m->eject_disc() ? "Disc ejected"
                                      : "The disc is locked in by the system; eject it from there (eject command in IRIX)");
        }
        status_frame(true);
    });
}

void Emulation::insert_disc(const QString& path) {
    post([this, path](Session& s) {
        auto* m = s.machine();
        if (!m) return;
        if (m->disc_in_drive() >= 0 && !m->eject_disc())
            emit note("The disc is locked in by the system; eject it from there first");
        else if (!m->insert_disc(path.toStdString()))
            emit failed("The disc could not be opened:\n\n" + path);
        status_frame(true);
    });
}

void Emulation::select_disc(int index) {
    post([this, index](Session& s) {
        auto* m = s.machine();
        if (!m || m->disc_in_drive() == index) return;
        if (m->disc_in_drive() >= 0 && !m->eject_disc())
            emit note("The disc is locked in by the system; eject it from there first");
        else
            m->select_disc(static_cast<std::size_t>(index));
        status_frame(true);
    });
}

void Emulation::next_disc() {
    post([](Session& s) {
        if (s.on()) s.machine()->request_next_disc();
    });
}

void Emulation::serial_input(unsigned port, const std::string& bytes) {
    post([port, bytes](Session& s) {
        if (!s.on()) return;
        for (char c : bytes) s.machine()->serial_input(channel_of(port), static_cast<u8>(c));
    });
}

void Emulation::key(SDL_Scancode code, bool down, bool repeat) {
    post([code, down, repeat](Session& s) {
        if (s.on()) send_key(*s.machine(), code, down, repeat);
    });
}

void Emulation::wheel(int steps) {
    post([this, steps](Session& s) {
        if (!s.on() || !steps) return;
        // To the guest's wheel, where away from the user counts negative; or,
        // if its driver knows no wheel (IRIX's), as keys if the setting asks.
        if (s.machine()->mouse_has_wheel()) {
            s.machine()->mouse_motion(0, 0, buttons_, -steps);
        } else if (const std::string& keys = s.settings().wheel_keys; keys != "off") {
            const bool pages = keys == "pages";
            const SDL_Scancode sc = steps > 0 ? (pages ? SDL_SCANCODE_PAGEUP : SDL_SCANCODE_UP)
                                              : (pages ? SDL_SCANCODE_PAGEDOWN : SDL_SCANCODE_DOWN);
            for (int i = 0; i < std::abs(steps); ++i) {
                send_key(*s.machine(), sc, true);
                send_key(*s.machine(), sc, false);
            }
        }
    });
}

void Emulation::mouse(int x, int y, unsigned buttons) {
    std::lock_guard lock(mouse_mutex_);
    mouse_inside_ = true;
    // Only the way between two clicks can be shortened.
    const std::size_t n = mouse_.size();
    if (n >= 2 && mouse_[n - 1].buttons == buttons && mouse_[n - 2].buttons == buttons) mouse_.back() = {x, y, buttons};
    else mouse_.push_back({x, y, buttons});
}

void Emulation::mouse_left() {
    std::lock_guard lock(mouse_mutex_);
    mouse_inside_ = false;
}

bool Emulation::take_picture(QImage& picture) {
    announced_ = false;
    std::lock_guard lock(picture_mutex_);
    if (!new_picture_) return false;
    new_picture_ = false;
    std::swap(picture, ready_);  // the old one is drawn into next
    return true;
}

// --- The machine's thread ----------------------------------------------------

void Emulation::run() {
    u64 next_frame = now_ns(), next_periodic = next_frame + 1000000000ull;
    while (!quit_) {
        if (auto* m = session_.machine()) {
            const u64 slice = static_cast<u64>(m->cycles_per_second() / 1000);  // 1 ms of guest time
            while (now_ns() < next_frame && !m->powered_off()) session_.run(slice);
            if (m->powered_off()) switch_off(true);
        } else {
            std::unique_lock lock(commands_mutex_);
            wake_.wait(lock, [this] { return quit_ || !commands_.empty(); });
        }
        const u64 now = now_ns();
        if (session_.on() && now < next_frame) continue;
        next_frame = std::max(next_frame + kFrameNs, now);
        if (now >= next_periodic) {
            next_periodic = now + 1000000000ull;
            session_.periodic();
        }
        frame();
        // The machine runs for at least as long again as making the picture
        // took, and four times as long while it is behind real time.
        if (picture_ns_) {
            const Pacer* pacer = session_.pacer();
            const u64 share = pacer && pacer->lag() > 0.05 ? 4 : 1;
            next_frame = std::max(next_frame, now_ns() + share * picture_ns_);
        }
        picture_ns_ = 0;
    }
    if (!screenshot_.empty() && session_.on() && !session_.save_screenshot(screenshot_))
        std::fprintf(stderr, "screenshot: no video signal\n");
    audio_.reset();
    session_.power_off();
}

void Emulation::frame() {
    std::vector<Command> commands;
    {
        std::lock_guard lock(commands_mutex_);
        commands.swap(commands_);
    }
    for (const Command& c : commands) c(session_);
    if (auto* m = session_.machine()) {
        if (volume_held_ && --volume_frames_ <= 0) {
            m->press_panel(*volume_held_, false);
            volume_held_.reset();
        }
        mouse_frame(*m);
        picture_frame(*m);
        status_frame();
    }
    for (unsigned port = 0; port < 2; ++port)
        if (!serial_[port].isEmpty()) {
            emit serial_output(port, serial_[port]);
            serial_[port].clear();
        }
}

void Emulation::forget_input() {
    steering_ = PointerSteering();
    mouse_cycles_ = 0;
    last_mouse_.reset();
    buttons_ = 0;
    button_wait_ = button_age_ = 0;
    std::lock_guard lock(mouse_mutex_);
    mouse_.clear();
}

// Where the system shows the board's hardware cursor (the X server does), its
// pointer is steered to where the host's is. Elsewhere the mouse can only be
// told how far the host's pointer moved.
// Paced by the guest's time: movements closer together than the mouse can
// send them arrive as one, which IRIX accelerates.
void Emulation::mouse_frame(Machine& m) {
    const u64 now = m.progress().cycles;
    if (now - mouse_cycles_ < static_cast<u64>(m.cycles_per_second() * kMouseSeconds)) return;
    mouse_cycles_ = now;
    Display* gfx = m.graphics();
    GuestPointer pointer;
    if (gfx && picture_ && (pointer.visible = gfx->cursor_position(pointer.x, pointer.y))) pointer.shape = gfx->cursor_shape();
    if (picture_) steering_.set_size(static_cast<int>(width_), static_cast<int>(height_));
    ++button_age_;
    int dx = 0, dy = 0;
    {
        std::lock_guard lock(mouse_mutex_);
        while (!mouse_.empty()) {
            const MouseState next = mouse_.front();
            if (pointer.visible) {
                steering_.set_target(next.x, next.y);
                last_mouse_.reset();
            } else {
                if (last_mouse_) dx += next.x - last_mouse_->x, dy += next.y - last_mouse_->y;
                last_mouse_ = next;
            }
            if (next.buttons == buttons_) {  // just a movement; the last one stays the target
                mouse_.pop_front();
                continue;
            }
            // The button goes down where the user pressed it, unless the
            // pointer cannot get there, and for long enough to be noticed.
            const bool there = !pointer.visible || (steering_.x() == next.x && steering_.y() == next.y);
            if ((!there && ++button_wait_ < 20) || button_age_ < 2) break;
            if (dx || dy) m.mouse_motion(dx, -dy, buttons_);
            dx = dy = 0;
            buttons_ = next.buttons;
            m.mouse_motion(0, 0, buttons_);
            button_wait_ = button_age_ = 0;
            mouse_.pop_front();
            break;
        }
        if (mouse_.empty() && !mouse_inside_) {
            steering_.release();
            last_mouse_.reset();
        }
    }
    if (const auto move = steering_.frame(pointer); move.dx || move.dy) dx += move.dx, dy += move.dy;
    if (dx || dy) m.mouse_motion(dx, -dy, buttons_);
}

void Emulation::show_no_picture() {
    picture_ = false;
    std::lock_guard lock(picture_mutex_);
    ready_ = QImage();
    new_picture_ = true;
    emit picture_ready();
}

void Emulation::picture_frame(Machine& m) {
    Display* gfx = m.graphics();
    if (!gfx || gfx->display_version() == shown_version_) return;
    shown_version_ = gfx->display_version();
    const u64 start = now_ns();
    if (!gfx->render(pixels_, width_, height_)) {
        if (picture_) show_no_picture();
        return;
    }
    picture_ = true;
    {
        std::lock_guard lock(picture_mutex_);
        const QSize size(static_cast<int>(width_), static_cast<int>(height_));
        if (ready_.size() != size || !ready_.isDetached()) ready_ = QImage(size, QImage::Format_RGB32);
        for (unsigned y = 0; y < height_; ++y)
            std::memcpy(ready_.scanLine(static_cast<int>(y)), pixels_.data() + std::size_t{y} * width_, width_ * sizeof(u32));
        new_picture_ = true;
    }
    picture_ns_ = now_ns() - start;
    if (!announced_.exchange(true)) emit picture_ready();
}

void Emulation::status_frame(bool force) {
    const u64 now = now_ns();
    if (!force && now < next_status_ns_) return;
    next_status_ns_ = now + 100000000ull;
    MachineStatus s;
    s.turbo = session_.turbo();
    s.turbo_available = session_.turbo_available();
    if (auto* m = session_.machine()) {
        const auto a = m->activity();
        s.on = true;
        s.picture = picture_;
        int x = 0, y = 0;
        s.pointer = m->graphics() && m->graphics()->cursor_position(x, y);
        s.panel = m->has_panel();
        if (const auto* d = m->panel_display()) s.has_display = true, s.display = *d;
        s.counts_pixels = m->graphics() && a.pixels;
        s.drive = m->has_cdrom_drive();
        s.disc = m->disc_in_drive();
        for (const auto& d : m->discs()) s.discs << QString::fromStdString(d);
        s.disk_active = a.disk != light_activity_.disk;
        s.cd_active = a.cdrom != light_activity_.cdrom;
        s.net_active = a.net_tx + a.net_rx != light_activity_.net_tx + light_activity_.net_rx;
        light_activity_ = a;
        s.load = status_.load, s.mpix = status_.mpix, s.mips = status_.mips;
        const double dt = static_cast<double>(now - meter_ns_) * 1e-9;
        const u64 instructions = a.instructions;
        if (meter_ns_ == 0) s.load = s.mpix = s.mips = 0;
        if (meter_ns_ == 0 || dt >= 0.5) {
            if (meter_ns_) {
                const double cycles = static_cast<double>(a.cycles - meter_activity_.cycles);
                const double idle = static_cast<double>(a.idle_cycles - meter_activity_.idle_cycles);
                s.load = cycles > 0 ? std::round(std::clamp(1.0 - idle / cycles, 0.0, 1.0) * 100) : 0.0;
                s.mpix = std::round(static_cast<double>(a.pixels - meter_activity_.pixels) / dt / 1e5) / 10;
                s.mips = std::round(static_cast<double>(instructions - meter_instructions_) / dt / 1e6);
            }
            meter_ns_ = now;
            meter_activity_ = a;
            meter_instructions_ = instructions;
        }
        s.speed = std::round(session_.pacer()->cpu_speed() * 10) / 10;
        s.lag = std::floor(session_.pacer()->lag());
    } else {
        for (const auto& d : session_.settings().cdroms) s.discs << QString::fromStdString(d);
    }
    if (!force && s == status_) return;
    status_ = s;
    emit status(s);
}

}  // namespace sg::app
