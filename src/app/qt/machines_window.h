// SPDX-License-Identifier: GPL-2.0-or-later
// The user's machines, laid out as in VirtualBox: a toolbar, the machines on the
// left, the selected one's details on the right. A started machine has its own window.
#pragma once

#include <QDialog>
#include <QMainWindow>
#include <QTimer>

#include <memory>

#include "app/qt/main_window.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;

namespace vb::app {

class MachinesWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MachinesWindow(const WindowOptions& options);

    void next_disc();
    void finish();  // ends the machine that runs, if one does

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QString selected() const;  // empty: none
    bool running(const QString& name) const { return !running_.isEmpty() && name == running_; }
    void fill(const QString& select);
    void show_selection();
    void show_preview();
    void warn(const QString& text);
    void new_machine();
    void add_from_file();
    void copy();
    void remove();
    void open_settings(int page);
    void start();  // or shows the window of the one that runs

    const WindowOptions options_;
    QListWidget* list_;
    QLabel *details_, *preview_;
    QAction *start_, *settings_, *copy_, *delete_, *close_;
    QTimer preview_timer_;
    QString running_;  // one at a time; empty: none
    // The machine started last. Its window is only deleted when the next one
    // starts: it may close while one of its own dialogs is still open.
    std::unique_ptr<MainWindow> machine_;
};

// Asks for what a new machine needs, and makes it.
class NewMachineDialog : public QDialog {
    Q_OBJECT

public:
    explicit NewMachineDialog(QWidget* parent);
    QString name() const;

protected:
    void accept() override;

private:
    void show_disk();
    void choose_disk();
    void suggest_nvram();

    QLineEdit *name_, *disk_file_, *nvram_;
    QComboBox *machine_, *disk_, *disk_size_;
    QWidget* disk_file_row_;
    QString suggested_nvram_;  // empty: none
};

}  // namespace vb::app
