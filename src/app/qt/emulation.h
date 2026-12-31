// SPDX-License-Identifier: GPL-2.0-or-later
// Runs the machine in a thread of its own and passes the picture, input and
// status between it and the Qt window. Only that thread touches the Session;
// the window hands it work with post().
#pragma once

#include <QImage>
#include <QObject>
#include <QStringList>

#include <SDL3/SDL_scancode.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "app/qt/pointer_steering.h"
#include "app/sdl_io.h"
#include "app/session.h"

namespace vb::app {

// What the window shows about the machine, sent ten times a second.
struct MachineStatus {
    bool on = false, picture = false, drive = false;
    bool panel = false;    // it has power and volume buttons
    bool counts_pixels = false;  // mpix says something
    bool pointer = false;  // the system shows its hardware cursor
    bool has_display = false;  // on the front panel
    Machine::PanelDisplay display;
    int disc = -1;         // in the drive; -1: empty
    QStringList discs;
    bool disk_active = false, cd_active = false, net_active = false;
    double load = 0, mpix = 0, mips = 0, speed = 0, lag = 0;
    bool turbo = false, turbo_available = false;
    bool operator==(const MachineStatus&) const = default;
};

class Emulation : public QObject {
    Q_OBJECT

public:
    using Command = std::function<void(Session&)>;

    explicit Emulation(Settings settings);
    ~Emulation() override;

    void start();
    // Powers the machine off and ends the thread, first saving the display to
    // `screenshot` if that is not empty.
    void stop(const std::string& screenshot = {});

    // Runs `c` on the machine's thread, between two frames.
    void post(Command c);

    void set_settings(const Settings& s);
    void power_on();
    void press_power_button();
    void press_volume(bool up);
    void reset();
    void set_turbo(bool on);
    void eject(bool force);
    void insert_disc(const QString& path);
    void select_disc(int index);
    void next_disc();
    void serial_input(unsigned port, const std::string& bytes);  // port 0 is the console

    // The newest picture (null: no signal); false if nothing changed since the last call.
    bool take_picture(QImage& picture);

    // The host's mouse, in pixels of the machine's screen.
    void mouse(int x, int y, unsigned buttons);
    void mouse_left();
    void wheel(int steps);  // away from the user is positive
    void key(SDL_Scancode code, bool down, bool repeat);

signals:
    void picture_ready();
    void status(const vb::app::MachineStatus& status);
    void serial_output(unsigned port, const QByteArray& bytes);
    void powered_on();
    void powered_off();  // by the system, not by stop()
    void not_powered_on(const QString& why);
    void note(const QString& text);     // for the status bar
    void failed(const QString& text);  // for a message box

private:
    struct MouseState {
        int x, y;
        unsigned buttons;
    };

    void run();
    void frame();
    void mouse_frame(Machine& m);
    void picture_frame(Machine& m);
    void status_frame(bool force = false);
    void switch_off();
    void forget_input();
    void show_no_picture();

    Session session_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::string screenshot_;

    std::mutex commands_mutex_;
    std::condition_variable wake_;
    std::vector<Command> commands_;

    std::mutex picture_mutex_;
    QImage ready_;
    bool new_picture_ = false;
    std::atomic<bool> announced_{false};

    std::mutex mouse_mutex_;
    std::deque<MouseState> mouse_;
    bool mouse_inside_ = false;

    // The machine's thread only.
    std::unique_ptr<AudioOutput> audio_;
    std::vector<u32> pixels_;
    unsigned width_ = 0, height_ = 0;
    u64 shown_version_ = ~0ull;
    bool picture_ = false;
    u64 picture_ns_ = 0;
    PointerSteering steering_;
    u64 mouse_cycles_ = 0;  // guest time of the last mouse_frame
    std::optional<MouseState> last_mouse_;  // for systems without a hardware cursor
    unsigned buttons_ = 0;
    int button_wait_ = 0, button_age_ = 0;
    std::optional<Machine::PanelButton> volume_held_;
    int volume_frames_ = 0;
    QByteArray serial_[2];
    MachineStatus status_;
    Machine::Activity light_activity_{}, meter_activity_{};
    u64 meter_instructions_ = 0, meter_ns_ = 0, next_status_ns_ = 0;
};

}  // namespace vb::app

Q_DECLARE_METATYPE(vb::app::MachineStatus)
