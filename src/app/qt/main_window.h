// SPDX-License-Identifier: GPL-2.0-or-later
// The window of a machine: its screen with menus, a status bar, the Settings
// dialog and the serial terminals. It is there as long as the machine is on.
#pragma once

#include <QLabel>
#include <QMainWindow>
#include <QToolButton>

#include <array>

#include "app/qt/emulation.h"
#include "app/qt/panel_display.h"
#include "app/qt/screen_widget.h"
#include "app/qt/terminal_window_qt.h"
#include "app/qt/window.h"

namespace vb::app {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    MainWindow(Settings settings, const WindowOptions& options);
    ~MainWindow() override;

    void start();  // shows the window and powers on
    void next_disc() { emulation_.next_disc(); }
    void finish();  // ends the machine and saves what changed

    void open_settings(int page);
    QImage picture() const { return screen_->picture(); }  // null: none

signals:
    void saved();   // the settings, to the file
    void closed();  // the machine is off and the window hidden

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void end();
    void create_menus();
    void create_status_bar();
    void show_status(const MachineStatus& s);
    void show_media();
    void note(const QString& text) { note_->setText(text); note_timer_.start(5000); }
    void warn(const QString& text);
    bool confirm(const QString& question, const QString& button);
    Settings current_settings() const;  // with the discs as they are in the drive's set now
    void use_settings(const Settings& s);
    void save();
    void insert_disc();
    void share_folder(const std::string& folder, bool read_only);
    void show_share_help();
    void save_screenshot();
    void toggle_full_screen();
    void original_size();
    void show_text();

    WindowOptions options_;
    Settings settings_;
    MachineStatus status_;
    bool shutting_down_ = false, finished_ = false;

    Emulation emulation_;
    ScreenWidget* screen_;
    std::array<QtTerminalWindow*, 2> terminals_{};

    QAction *power_, *power_off_, *reset_, *volume_up_, *volume_down_;
    QAction *eject_, *force_eject_, *insert_, *next_, *full_screen_, *show_bar_;
    QMenu *media_, *share_;
    QAction *share_read_only_, *share_stop_;
    QList<QAction*> media_items_;
    QLabel *note_, *power_light_, *disk_light_, *cd_light_, *net_light_, *load_, *gfx_, *speed_, *lag_, *model_;
    QToolButton* turbo_;
    PanelDisplay* panel_display_;
    QTimer note_timer_;
};

void show_about(QWidget* parent, const std::string& log_file);

}  // namespace vb::app
