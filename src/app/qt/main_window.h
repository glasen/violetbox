// SPDX-License-Identifier: GPL-2.0-or-later
// The Qt main window: the machine's screen with menus, a status bar, the
// Settings dialog and the serial terminals.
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

namespace sg::app {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    MainWindow(Settings settings, const WindowOptions& options);
    ~MainWindow() override;

    void begin();  // once shown: powers on, or asks for what is missing
    void next_disc() { emulation_.next_disc(); }
    void finish();  // ends the machine and saves the settings

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void create_menus();
    void create_status_bar();
    void show_status(const MachineStatus& s);
    void show_media();
    void note(const QString& text) { note_->setText(text); note_timer_.start(5000); }
    void warn(const QString& text);
    bool confirm(const QString& question, const QString& button);
    void power_button();
    void open_settings();
    void use_settings(const Settings& s, bool save);
    void save_settings_to(const QString& path);
    void open_settings_file();
    void save_settings_file();
    void insert_disc();
    void share_folder(const std::string& folder, bool read_only);
    void show_share_help();
    void save_screenshot();
    void toggle_full_screen();
    void original_size();
    void show_text();

    WindowOptions options_;
    Settings settings_;
    QString settings_path_;
    MachineStatus status_;
    bool quit_after_power_off_ = false, quit_ = false, finished_ = false;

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

}  // namespace sg::app
