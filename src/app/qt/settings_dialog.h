// SPDX-License-Identifier: GPL-2.0-or-later
// The settings of the machine and of how it runs, everything the command
// line can set.
#pragma once

#include <QDialog>

#include "app/settings.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabWidget;

namespace vb::app {

class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    // `file`: the machine's settings file, whose name is the machine's.
    SettingsDialog(const Settings& settings, bool running, const QString& file, QWidget* parent = nullptr);

    const Settings& settings() const { return edit_; }
    QString name() const;
    void show_page(int page);  // in the order of the tabs
    bool power_on() const { return power_on_; }  // "OK and Power On" was chosen

    static constexpr const char* kDiscFilter = "CD-ROM images (*.iso *.img *.bin *.raw *.cdr);;All files (*)";
    static constexpr const char* kNvramFilter = "NVRAM images (*.bin *.nvram *.nvr);;All files (*)";
    static constexpr const char* kDiskFilter = "Disk images (*.img *.raw *.dsk *.hd *.hdd);;All files (*)";
    static constexpr const char* kSettingsFilter = "Settings (*.ini *.conf *.cfg);;All files (*)";
    // Where a file chooser starts: beside `current`, else in that folder of
    // the user's Violetbox folder.
    static QString share_help();  // how to use the shared folder in IRIX
    static QString start_folder(const QString& current, const char* folder);
    static void add_disk_sizes(QComboBox* box);  // in MiB

protected:
    void accept() override;

private:
    QWidget* machine_page();
    QWidget* storage_page();
    QWidget* network_page();
    QWidget* performance_page();
    QWidget* sound_mouse_page();
    void fill_machine();   // the choices that depend on each other
    void show_prom();
    void show_network();
    void add_disc();
    void move_disc(int by);
    void new_nvram();
    void new_disk();
    bool read(QString& error);  // the widgets into edit_

    Settings edit_;
    const bool running_;
    const QString file_;
    bool power_on_ = false;

    QTabWidget* tabs_;
    QComboBox *machine_, *cpu_, *clock_, *processors_, *memory_, *graphics_, *console_;
    QLabel *prom_, *notes_;
    QLineEdit *name_, *prom_dir_, *nvram_, *disk_;
    QComboBox* disk_size_;
    QListWidget* discs_;
    QComboBox* net_;
    QLineEdit *tap_, *mac_;
    QLabel *tap_label_, *net_help_;
    QWidget *forwards_box_, *share_box_;
    QLineEdit* share_;
    QCheckBox* share_read_only_;
    QListWidget* forwards_;
    QComboBox *timing_, *log_, *wheel_;
    QCheckBox *idle_, *scsi_, *jit_, *cache_, *audio_, *audio_in_;
};

}  // namespace vb::app
