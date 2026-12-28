// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/main_window.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QIcon>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QScreen>
#include <QStandardPaths>
#include <QStatusBar>

#include <cstdlib>
#include <filesystem>

#include "app/proms.h"
#include "app/qt/irix_style.h"
#include "app/qt/settings_dialog.h"
#include "app/qt/window_frame.h"

namespace sg::app {

namespace {

constexpr const char* kName = "Violetbox";

QString str(const std::string& s) { return QString::fromStdString(s); }

// Menu texts and file names: an ampersand would underline the next letter.
QString menu_text(QString s) { return s.replace('&', "&&"); }

void set_light(QLabel* label, const QString& text, bool on, const char* colour) {
    const QString s = QString("<span style=\"color:%1\">●</span> %2").arg(on ? colour : "#808080", text.toHtmlEscaped());
    if (label->text() != s) label->setText(s);
}

}  // namespace

MainWindow::MainWindow(Settings settings, const WindowOptions& options)
    : options_(options), settings_(std::move(settings)), emulation_(settings_), screen_(new ScreenWidget(emulation_)) {
    settings_path_ = str(options.settings_file.empty() ? user_file("settings.ini") : options.settings_file);
    setWindowTitle(kName);
    if (settings_.look == "irix") WindowFrame::attach(this);
    setCentralWidget(screen_);
    for (unsigned port = 0; port < 2; ++port)
        terminals_[port] = new QtTerminalWindow(QString("%1 - Serial Port %2").arg(kName).arg(port + 1),
                                                [this, port](const std::string& s) { emulation_.serial_input(port, s); }, this);
    if (settings_.look == "irix")
        for (auto* t : terminals_) WindowFrame::attach(t);
    create_menus();
    create_status_bar();

    connect(&emulation_, &Emulation::status, this, &MainWindow::show_status);
    connect(&emulation_, &Emulation::note, this, &MainWindow::note);
    connect(&emulation_, &Emulation::failed, this, &MainWindow::warn);
    connect(&emulation_, &Emulation::serial_output, this,
            [this](unsigned port, const QByteArray& bytes) { terminals_[port]->feed(bytes); });
    connect(&emulation_, &Emulation::powered_on, this, [this] {
        for (auto* t : terminals_) t->clear();
        if (!settings_.graphics) terminals_[0]->show();  // the console is there
    });
    connect(&emulation_, &Emulation::powered_off, this, [this](bool by_itself) {
        if (by_itself) note("The machine has powered itself off");
        if (quit_after_power_off_) {
            quit_ = true;
            while (QWidget* dialog = QApplication::activeModalWidget())
                if (!dialog->close()) break;
            close();
        }
    });
    connect(screen_, &ScreenWidget::hotkey, this, [this](char letter) {
        if (letter == 'F') toggle_full_screen();
        else if (letter == 'P') power_button();
        else emulation_.next_disc();
    });
    show_status({});
    original_size();
    screen_->setFocus();
    emulation_.start();
}

MainWindow::~MainWindow() { finish(); }

void MainWindow::begin() {
    PromImage prom;
    std::string error;
    if (options_.power_on) emulation_.power_on();
    else if (!select_prom(settings_, prom, error)) open_settings();  // no PROM for the machine yet
}

void MainWindow::finish() {
    if (finished_) return;
    finished_ = true;
    if (status_.on) {
        settings_.cdroms.clear();
        for (const QString& d : status_.discs) settings_.cdroms.push_back(d.toStdString());
    }
    emulation_.stop(options_.screenshot);
    if (!options_.power_on && options_.settings_file.empty()) save_settings_to(settings_path_);
}

// --- Menus ---------------------------------------------------------------------

void MainWindow::create_menus() {
    // No underlined letters: Alt belongs to the machine. The keys after the
    // tab are handled by the screen.
    QMenu* machine = menuBar()->addMenu("Machine");
    power_ = machine->addAction("Power On\tCtrl+Alt+P", this, &MainWindow::power_button);
    machine->addSeparator();
    reset_ = machine->addAction("Reset...", this, [this] {
        if (confirm("Reset the machine without shutting the system down?", "Reset")) emulation_.reset();
    });
    power_off_ = machine->addAction("Power Off Now...", this, [this] {
        if (confirm("Power off without shutting the system down?", "Power Off")) emulation_.power_off();
    });
    machine->addSeparator();
    volume_up_ = machine->addAction("Volume Up", this, [this] { emulation_.press_volume(true); });
    volume_down_ = machine->addAction("Volume Down", this, [this] { emulation_.press_volume(false); });
    machine->addSeparator();
    machine->addAction("Settings...", this, &MainWindow::open_settings);
    machine->addAction("Open Settings File...", this, &MainWindow::open_settings_file);
    machine->addAction("Save Settings As...", this, &MainWindow::save_settings_file);
    machine->addSeparator();
    machine->addAction("Quit", this, &QWidget::close);

    media_ = menuBar()->addMenu("Media");
    insert_ = media_->addAction("Insert CD-ROM...", this, &MainWindow::insert_disc);
    eject_ = media_->addAction("Eject", this, [this] { emulation_.eject(false); });
    force_eject_ = media_->addAction("Force Eject", this, [this] { emulation_.eject(true); });
    force_eject_->setToolTip("Also when the system has locked the disc in");
    next_ = media_->addAction("Next Disc in Set\tCtrl+Alt+E", this, [this] { emulation_.next_disc(); });
    media_->addSeparator();
    share_ = media_->addMenu("Shared Folder");
    share_->addAction("Choose Folder...", this, [this] {
        const QString f = QFileDialog::getExistingDirectory(this, "Folder to Share with the Machine",
                                                            settings_.share.empty() ? QDir::homePath() : str(settings_.share));
        if (f.isEmpty()) return;
        const bool first = settings_.share.empty();
        share_folder(f.toStdString(), settings_.share_read_only);
        if (first) show_share_help();
    });
    share_read_only_ = share_->addAction("Read-Only", this, [this](bool on) { share_folder(settings_.share, on); });
    share_read_only_->setCheckable(true);
    share_stop_ = share_->addAction("Stop Sharing", this, [this] { share_folder({}, settings_.share_read_only); });
    share_->addSeparator();
    share_->addAction("How to Use It in IRIX", this, &MainWindow::show_share_help);

    QMenu* view = menuBar()->addMenu("View");
    for (unsigned port = 0; port < 2; ++port) {
        QAction* a = view->addAction(port ? "Serial Port 2" : "Serial Port 1 (Console)");
        a->setCheckable(true);
        connect(a, &QAction::triggered, terminals_[port], &QWidget::setVisible);
        connect(terminals_[port], &QtTerminalWindow::visibility_changed, a, &QAction::setChecked);
    }
    view->addSeparator();
    full_screen_ = view->addAction("Full Screen\tCtrl+Alt+F", this, &MainWindow::toggle_full_screen);
    full_screen_->setCheckable(true);
    view->addAction("Original Size", this, &MainWindow::original_size);
    show_bar_ = view->addAction("Status Bar");
    show_bar_->setCheckable(true);
    show_bar_->setChecked(true);
    connect(show_bar_, &QAction::toggled, this, [this](bool on) { statusBar()->setVisible(on && !isFullScreen()); });
    view->addSeparator();
    view->addAction("Save Screenshot...", this, &MainWindow::save_screenshot);

    menuBar()->addSeparator();
    QMenu* help = menuBar()->addMenu("Help");
    help->addAction("Keyboard and Mouse", this, [this] {
        QMessageBox::information(this, "Keyboard and Mouse",
                                 "<p>The mouse is not captured: the machine's pointer follows yours once the system shows it "
                                 "(on the IRIX desktop).</p><table cellpadding=\"3\">"
                                 "<tr><td>Ctrl+Alt+P</td><td>Power button (power on when off)</td></tr>"
                                 "<tr><td>Ctrl+Alt+E</td><td>Next CD-ROM in the set</td></tr>"
                                 "<tr><td>Ctrl+Alt+F</td><td>Full screen on or off</td></tr></table>"
                                 "<p>All other keys go to the machine, by their position on the keyboard. In a serial terminal, "
                                 "Ctrl+Shift+C and Ctrl+Shift+V copy and paste.</p>");
    });
    help->addAction("About Violetbox", this, [this] {
        QMessageBox::about(this, "About Violetbox",
                           QString("<p><b>Violetbox %1</b><br>An SGI Indy, Indigo2 and Onyx emulator</p>"
                                   "<p>Based on SiliconGhost, Copyright (C) 2026 Andy Taylor<br>GNU General Public License, version 2 or later</p>"
                                   "<p>Window: Qt %2%3</p><p>SGI, Indy and IRIX are trademarks of their owners.</p>")
                               .arg(SG_VERSION, qVersion(),
                                    options_.log_file.empty() ? QString() : "<br>Messages: " + str(options_.log_file).toHtmlEscaped()));
    });
}

void MainWindow::show_media() {
    share_->setTitle(settings_.share.empty() ? QString("Shared Folder") : "Shared Folder: " + menu_text(QDir(str(settings_.share)).dirName()));
    share_read_only_->setChecked(settings_.share_read_only);
    share_stop_->setEnabled(!settings_.share.empty());
    qDeleteAll(media_items_);
    media_items_.clear();
    if (!status_.discs.isEmpty()) media_items_ << media_->addSeparator();
    for (int i = 0; i < status_.discs.size(); ++i) {
        QAction* a = media_->addAction(menu_text(QFileInfo(status_.discs[i]).fileName()), this, [this, i] { emulation_.select_disc(i); });
        a->setCheckable(true);
        a->setChecked(i == status_.disc);
        a->setEnabled(status_.drive);
        // Clicking toggles the mark at once; the drive has the last word.
        connect(a, &QAction::triggered, this, [this, a, i] { a->setChecked(i == status_.disc); });
        media_items_ << a;
    }
    media_items_ << media_->addSeparator();
    QAction* disk = media_->addAction(settings_.disk.empty() ? QString("No hard disk")
                                                             : "Hard disk: " + menu_text(QFileInfo(str(settings_.disk)).fileName()));
    disk->setEnabled(false);
    media_items_ << disk;
}

// --- Status --------------------------------------------------------------------

void MainWindow::create_status_bar() {
    if (settings_.look == "irix") {
        statusBar()->setSizeGripEnabled(false);  // the window's frame is there to resize it
        statusBar()->setContentsMargins(6, 0, 6, 0);
    }
    auto label = [this](const char* tip) {
        auto* l = new QLabel;
        l->setToolTip(tip);
        statusBar()->addPermanentWidget(l);
        return l;
    };
    note_ = new QLabel;
    statusBar()->addWidget(note_, 1);
    note_timer_.setSingleShot(true);
    connect(&note_timer_, &QTimer::timeout, note_, &QLabel::clear);
    lag_ = label("This computer cannot run the machine fast enough to keep its clocks to real time");
    load_ = label("Time the machine's CPU is not idle");
    gfx_ = label("Pixels drawn by the graphics board per second");
    speed_ = label("");
    turbo_ = new QToolButton;
    turbo_->setText("Turbo");
    turbo_->setCheckable(true);
    turbo_->setFocusPolicy(Qt::NoFocus);
    turbo_->setToolTip("Maximum speed, with fast disk and network, until pressed again");
    connect(turbo_, &QToolButton::clicked, this, [this](bool on) { emulation_.set_turbo(on); });
    statusBar()->addPermanentWidget(turbo_);
    power_light_ = label("");
    disk_light_ = label("Hard disk activity");
    cd_light_ = label("CD-ROM activity");
    net_light_ = label("Ethernet frames sent or received");
    model_ = label("");
}

void MainWindow::show_status(const MachineStatus& s) {
    const bool first = !power_->data().toBool();  // nothing shown yet
    power_->setData(true);
    const bool media = first || s.discs != status_.discs || s.disc != status_.disc || s.drive != status_.drive;
    status_ = s;
    power_->setEnabled(!s.on || s.panel);
    power_->setText(s.on ? "Power Button (Shut Down)\tCtrl+Alt+P" : "Power On\tCtrl+Alt+P");
    for (QAction* a : {power_off_, reset_}) a->setEnabled(s.on);
    for (QAction* a : {volume_up_, volume_down_}) a->setEnabled(s.on && s.panel);
    insert_->setEnabled(s.drive);
    eject_->setEnabled(s.drive && s.disc >= 0);
    force_eject_->setEnabled(s.drive && s.disc >= 0);
    next_->setEnabled(s.drive && !s.discs.isEmpty());
    if (media) show_media();

    set_light(power_light_, "Power", s.on, "#30b030");
    set_light(disk_light_, "Disk", s.disk_active, "#e09000");
    QString cd = "CD";
    if (s.on && s.drive) cd += s.disc >= 0 ? ": " + QFileInfo(s.discs.value(s.disc)).fileName().left(24) : QString(": empty");
    set_light(cd_light_, cd, s.cd_active, "#e09000");
    set_light(net_light_, "Net", s.net_active, "#2090e0");
    for (QLabel* l : {load_, speed_}) l->setVisible(s.on);
    gfx_->setVisible(s.on && s.counts_pixels);
    load_->setText(QString("CPU %1%").arg(s.load, 0, 'f', 0));
    gfx_->setText(QString("GFX %1 Mpix/s").arg(s.mpix, 0, 'f', 1));
    speed_->setText(s.speed > 0 ? QString("Speed %1x").arg(s.speed, 0, 'f', 1) : QString("Speed -"));
    speed_->setToolTip(QString("How many times as fast as a real %1 MHz CPU it runs when busy.\nNow: %2 million instructions a second.")
                           .arg(settings_.cpu_mhz, 0, 'f', 0)
                           .arg(s.mips, 0, 'f', 0));
    lag_->setVisible(s.on && s.lag >= 1);
    lag_->setText(QString("<font color=\"#c04000\">Behind %1 s</font>").arg(s.lag, 0, 'f', 0));
    turbo_->setEnabled(s.turbo_available);
    turbo_->setChecked(s.turbo_available && s.turbo);
    screen_->set_guest_pointer(s.pointer);
    show_text();
    if (!s.on) {  // while it is on, the settings may already be newer than the machine
        const CpuModel* model = find_cpu_model(settings_.cpu);
        model_->setText((settings_.processors > 1 ? QString("%1 x ").arg(settings_.processors) : QString()) + QString("%1 %2 MHz, %3 MB")
                            .arg((model ? QString(model->label) : str(settings_.cpu)).section(" (", 0, 0))
                            .arg(settings_.cpu_mhz, 0, 'f', 0)
                            .arg(settings_.ram_mb));
    }
}

void MainWindow::show_text() {
    screen_->set_text(!status_.on          ? "Powered off\n\nMachine > Power On starts it"
                      : settings_.graphics ? "No video signal\n\nThe console may be on View > Serial Port 1"
                                           : "No graphics board\n\nThe console is on View > Serial Port 1");
}

void MainWindow::warn(const QString& text) { QMessageBox::warning(this, kName, text); }

bool MainWindow::confirm(const QString& question, const QString& button) {
    QMessageBox box(QMessageBox::Warning, kName, question, QMessageBox::Cancel, this);
    box.setInformativeText("The system gets no chance to save its data. This can damage its file system.");
    const QPushButton* yes = box.addButton(button, QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    return box.clickedButton() == yes;
}

void MainWindow::power_button() {
    if (status_.on) emulation_.press_power_button();
    else emulation_.power_on();
}

// --- Settings and files ----------------------------------------------------------

void MainWindow::open_settings() {
    Settings current = settings_;
    if (status_.on) {
        current.cdroms.clear();
        for (const QString& d : status_.discs) current.cdroms.push_back(d.toStdString());
    }
    SettingsDialog dialog(current, status_.on, QDir::toNativeSeparators(settings_path_), this);
    if (dialog.exec() != QDialog::Accepted) return;
    use_settings(dialog.settings(), true);
    if (status_.on) note("Settings saved; most take effect at the next power-on");
    else if (dialog.power_on()) emulation_.power_on();
}

void MainWindow::use_settings(const Settings& s, bool save) {
    settings_ = s;
    apply_log_level(s.log);
    emulation_.set_settings(s);
    if (!status_.on) {
        status_.discs.clear();
        for (const auto& d : s.cdroms) status_.discs << str(d);
        show_status(status_);
    }
    show_media();
    if (save) save_settings_to(settings_path_);
}

void MainWindow::save_settings_to(const QString& path) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path.toStdString()).parent_path(), ec);
    std::string error;
    if (save_settings(path.toStdString(), settings_, error)) return;
    if (finished_) std::fprintf(stderr, "settings: %s\n", error.c_str());
    else warn("The settings could not be saved:\n\n" + str(error));
}

void MainWindow::open_settings_file() {
    const QString f = QFileDialog::getOpenFileName(this, "Open Settings File", QFileInfo(settings_path_).absolutePath(),
                                                   SettingsDialog::kSettingsFilter);
    if (f.isEmpty()) return;
    Settings s;
    std::string error;
    if (!load_settings(f.toStdString(), s, error)) {
        warn(str(error));
        return;
    }
    settings_path_ = f;
    use_settings(s, false);
    note(status_.on ? "Settings loaded; they take effect at the next power-on" : "Settings loaded");
}

void MainWindow::save_settings_file() {
    const QString f = QFileDialog::getSaveFileName(this, "Save Settings As", settings_path_, SettingsDialog::kSettingsFilter);
    if (f.isEmpty()) return;
    settings_path_ = f;
    save_settings_to(f);
    note("Settings saved to " + QFileInfo(f).fileName());
}

void MainWindow::insert_disc() {
    const QString f = QFileDialog::getOpenFileName(
        this, "Insert CD-ROM", SettingsDialog::start_folder(status_.discs.value(std::max(0, status_.disc)), "diskImages"),
        SettingsDialog::kDiscFilter);
    if (!f.isEmpty()) emulation_.insert_disc(f);
}

// At once, unlike other settings.
void MainWindow::share_folder(const std::string& folder, bool read_only) {
    Settings s = settings_;
    if (status_.on) {
        s.cdroms.clear();
        for (const QString& d : status_.discs) s.cdroms.push_back(d.toStdString());
    }
    s.share = folder, s.share_read_only = read_only;
    // A machine described on the command line does not replace the saved one.
    const bool save = !options_.power_on || !options_.settings_file.empty();
    use_settings(s, save);
    note(folder.empty() ? QString("No folder is shared") : "Shared" + QString(save ? ": " : " until Violetbox is closed: ") + str(folder));
}

void MainWindow::show_share_help() {
    QMessageBox box(QMessageBox::NoIcon, "Shared Folder", SettingsDialog::share_help(), QMessageBox::Ok, this);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse);
    box.exec();
}

void MainWindow::save_screenshot() {
    const QImage picture = screen_->picture().copy();
    if (picture.isNull()) {
        note("There is no picture to save");
        return;
    }
    const QString name = "Violetbox " + QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss") + ".png";
    const QString f = QFileDialog::getSaveFileName(
        this, "Save Screenshot", QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).filePath(name),
        "PNG pictures (*.png)");
    if (!f.isEmpty() && !picture.save(f, "PNG")) warn("The screenshot could not be saved.");
}

// --- The window --------------------------------------------------------------------

void MainWindow::toggle_full_screen() { setWindowState(windowState() ^ Qt::WindowFullScreen); }

void MainWindow::changeEvent(QEvent* event) {
    if (event->type() == QEvent::WindowStateChange) {
        menuBar()->setVisible(!isFullScreen());
        statusBar()->setVisible(!isFullScreen() && show_bar_->isChecked());
        full_screen_->setChecked(isFullScreen());
    }
    QMainWindow::changeEvent(event);
}

// One pixel of the machine is one of the screen, if it fits there.
void MainWindow::original_size() {
    if (isFullScreen() || isMaximized()) showNormal();
    menuBar()->ensurePolished();
    const QMargins frame = contentsMargins();  // with the IRIX look
    const QSize bars(frame.left() + frame.right(),
                     frame.top() + frame.bottom() + menuBar()->heightForWidth(1280) + (show_bar_->isChecked() ? statusBar()->sizeHint().height() : 0));
    QSizeF size = QSizeF(1280, 1024) / devicePixelRatioF();
    if (const QScreen* s = screen()) {
        const QSizeF room = s->availableSize() - bars - QSize(0, frame.isNull() ? 40 : 0);  // and a title bar
        if (size.width() > room.width() || size.height() > room.height()) size.scale(room, Qt::KeepAspectRatio);
    }
    resize(size.toSize() + bars);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (quit_ || !status_.on) {
        for (auto* t : terminals_) t->hide();
        event->accept();
        QApplication::quit();
        return;
    }
    event->ignore();
    if (QApplication::activeModalWidget()) return;
    QMessageBox box(QMessageBox::Question, kName, quit_after_power_off_ ? "The system is still shutting down." : "Shut down the system first?",
                    QMessageBox::Cancel, this);
    box.setInformativeText("The window closes when it has finished. Quitting now can damage its file system.");
    const QPushButton* down = quit_after_power_off_ || !status_.panel ? nullptr : box.addButton("Shut Down and Quit", QMessageBox::AcceptRole);
    const QPushButton* now = box.addButton("Quit Now", QMessageBox::DestructiveRole);
    if (down) box.setDefaultButton(const_cast<QPushButton*>(down));
    box.exec();
    if (quit_) return;
    if (down && box.clickedButton() == down) {
        if (!status_.on) {  // it went off meanwhile
            quit_ = true;
            QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection);
            return;
        }
        quit_after_power_off_ = true;
        emulation_.press_power_button();
    } else if (box.clickedButton() == now) {
        quit_ = true;
        QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection);
    }
}

// --- Start -------------------------------------------------------------------------

namespace {

// Alt alone must not move the focus to the menu bar.
class Style : public QProxyStyle {
public:
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const override {
        return hint == SH_MenuBar_AltKeyNavigation ? 0 : QProxyStyle::styleHint(hint, option, widget, data);
    }
};

}  // namespace

int run_window(Settings settings, const WindowOptions& options, volatile std::sig_atomic_t& stop,
               volatile std::sig_atomic_t& next_disc) {
    // Qt ends the program if it finds no display.
    if (!std::getenv("WAYLAND_DISPLAY") && !std::getenv("DISPLAY") && !std::getenv("QT_QPA_PLATFORM")) return -1;
    static int argc = 1;
    static char name[] = "violetbox";
    static char* argv[] = {name, nullptr};
    QApplication app(argc, argv);
    QApplication::setApplicationName(kName);
    QGuiApplication::setDesktopFileName(name);  // GNOME takes a window's icon from this .desktop file
    QApplication::setWindowIcon(QIcon(":/icon.png"));
    QApplication::setQuitOnLastWindowClosed(false);
    if (!options.power_on && options.settings_file.empty()) {
        const std::string path = user_file("settings.ini");
        Settings saved;
        std::string error;
        if (!std::filesystem::exists(path)) settings = first_run_settings();
        else if (load_settings(path, saved, error)) settings = saved;
    }
    if (settings.look == "irix") {
        IrixStyle::apply(app);
        WindowFrame::attach_to_all();
    } else {
        app.setStyle(new Style);
    }
    MainWindow window(std::move(settings), options);
    window.show();
    QTimer signals_timer;
    QObject::connect(&signals_timer, &QTimer::timeout, &window, [&] {
        if (stop) {
            stop = 0;
            QApplication::exit(0);
        }
        if (next_disc) {
            next_disc = 0;
            window.next_disc();
        }
    });
    signals_timer.start(100);
    QTimer::singleShot(0, &window, &MainWindow::begin);
    const int result = QApplication::exec();
    window.finish();
    return result;
}

}  // namespace sg::app
