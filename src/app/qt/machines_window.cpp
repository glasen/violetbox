// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/machines_window.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QProgressDialog>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QToolBar>

#include <atomic>
#include <thread>

#include "app/machines.h"
#include "app/qt/settings_dialog.h"

namespace vb::app {

namespace {

QString str(const std::string& s) { return QString::fromStdString(s); }

QString size_text(const std::string& file) { return QLocale().formattedDataSize(static_cast<qint64>(space_used(file))); }

QString processor_text(const Settings& s) {
    const CpuModel* model = find_cpu_model(s.cpu);
    return (s.processors > 1 ? QString("%1 x ").arg(s.processors) : QString()) +
           QString("%1, %2 MHz").arg(model ? QString(model->label) : str(s.cpu)).arg(s.cpu_mhz, 0, 'f', 0);
}

// A tile in the colour of the machine's case.
QIcon machine_icon(const Settings& s) {
    const struct {
        const char *id, *text, *colour;
    } kinds[] = {{"indy", "Indy", "#3f6fb5"}, {"indigo2", "I2", "#2a8c8c"}, {"indigo2-impact", "I2", "#6b4fa0"},
                 {"indigo2-r10000", "I2", "#6b4fa0"}, {"onyx", "Onyx", "#3a3347"}};
    QPixmap tile(96, 96);
    tile.fill(Qt::transparent);
    QPainter p(&tile);
    p.setRenderHint(QPainter::Antialiasing);
    for (const auto& k : kinds)
        if (s.machine == k.id) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(k.colour));
            p.drawRoundedRect(4, 4, 88, 88, 14, 14);
            QFont font = p.font();
            font.setPixelSize(30);
            font.setBold(true);
            p.setFont(font);
            p.setPen(Qt::white);
            p.drawText(tile.rect(), Qt::AlignCenter, k.text);
        }
    return tile;
}

// A machine in the list: its icon, its name in bold and below it whether it runs.
class MachineDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static constexpr int kState = Qt::UserRole;

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return {180, 56}; }
    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const QStyle* style = option.widget->style();
        style->drawPrimitive(QStyle::PE_PanelItemViewItem, &option, p, option.widget);
        const QRect r = option.rect.adjusted(8, 8, -8, -8);
        index.data(Qt::DecorationRole).value<QIcon>().paint(p, QRect(r.topLeft(), QSize(r.height(), r.height())));
        const QRect text = r.adjusted(r.height() + 10, 0, 0, 0);
        const bool chosen = option.state & QStyle::State_Selected;
        p->save();
        p->setPen(option.palette.color(chosen ? QPalette::HighlightedText : QPalette::Text));
        QFont bold = option.font;
        bold.setBold(true);
        p->setFont(bold);
        p->drawText(text, Qt::AlignTop | Qt::AlignLeft, QFontMetrics(bold).elidedText(index.data().toString(), Qt::ElideRight, text.width()));
        p->setFont(option.font);
        p->drawText(text, Qt::AlignBottom | Qt::AlignLeft, index.data(kState).toString());
        p->restore();
    }
};

// What the machine is, in the sections of its settings; a title opens that page.
QString details_text(const QString& name, const Settings& s) {
    QString html;
    const auto section = [&html](const char* title, int page, const QList<std::pair<QString, QString>>& rows) {
        html += QString("<h3><a href=\"%1\">%2</a></h3><table cellpadding=\"2\">").arg(page).arg(title);
        for (const auto& [what, value] : rows)
            html += "<tr><td width=\"130\">" + what + ":</td><td>" + value.toHtmlEscaped() + "</td></tr>";
        html += "</table>";
    };
    const auto file = [](const std::string& path) { return path.empty() ? QString("none") : QFileInfo(str(path)).fileName(); };
    const GraphicsModel* board = find_graphics_model(s.graphics_board);
    section("General", 0, {{"Name", name}, {"Machine", platform_of(s).label}});
    section("System", 0, {{"Processor", processor_text(s)}, {"Memory", QString("%1 MB").arg(s.ram_mb)},
                          {"Graphics", s.graphics && board ? QString(board->label) : QString("none")},
                          {"PROM", s.builtin_prom() ? QString("built-in") : str(s.prom_dir)}});
    const QString size = QLocale().formattedDataSize(QFileInfo(str(s.disk)).size());
    QStringList discs;
    for (const std::string& d : s.cdroms) discs << file(d);
    section("Storage", 1, {{"Hard disk", s.disk.empty() ? QString("none") : !QFileInfo::exists(str(s.disk)) ? file(s.disk) + " (missing)" : file(s.disk) + " (" + size + ")"},
                           {"CD-ROMs", discs.isEmpty() ? QString("none") : discs.join(", ")}, {"NVRAM", file(s.nvram)}});
    section("Network", 2, {{"Connection", s.net == "user" ? QString("through this computer (NAT)") : s.net == "none" ? QString("none") : str(s.net)},
                           {"Shared folder", s.share.empty() ? QString("none") : str(s.share) + (s.share_read_only ? " (read-only)" : "")}});
    const char* timing = s.timing == Pacer::Mode::Cycle ? "Cycle" : s.timing == Pacer::Mode::Max ? "Maximum" : s.timing == Pacer::Mode::Free ? "Free" : "Real time";
    section("Performance", 3, {{"Timing", timing}});
    section("Sound", 4, {{"Playback", s.audio ? "on" : "off"}, {"Recording", s.audio_in ? "on" : "off"}});
    return html;
}

}  // namespace

MachinesWindow::MachinesWindow(const WindowOptions& options) : options_(options) {
    setWindowTitle("Violetbox");
    list_ = new QListWidget;
    list_->setItemDelegate(new MachineDelegate(list_));
    list_->setContextMenuPolicy(Qt::ActionsContextMenu);
    details_ = new QLabel;
    details_->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::TextSelectableByMouse);
    details_->setWordWrap(true);
    details_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    details_->setMargin(12);
    preview_ = new QLabel;
    preview_->setFixedSize(256, 205);  // as 1280 x 1024
    preview_->setAlignment(Qt::AlignCenter);
    preview_->setStyleSheet("background: black; color: white");
    auto* right = new QWidget;
    auto* layout = new QHBoxLayout(right);
    layout->addWidget(details_, 1);
    layout->addWidget(preview_, 0, Qt::AlignTop);
    auto* scroll = new QScrollArea;
    scroll->setWidget(right);
    scroll->setWidgetResizable(true);
    auto* split = new QSplitter;
    split->addWidget(list_);
    split->addWidget(scroll);
    split->setStretchFactor(1, 1);
    split->setSizes({260, 700});
    setCentralWidget(split);

    auto* bar = addToolBar("Machine");
    bar->setMovable(false);
    bar->setContextMenuPolicy(Qt::PreventContextMenu);  // it cannot be hidden
    bar->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    bar->setIconSize(QSize(32, 32));
    const auto icon = [this](const char* name, QStyle::StandardPixmap other) { return QIcon::fromTheme(name, style()->standardIcon(other)); };
    QMenu* menu = menuBar()->addMenu("Machine");
    QAction* make = menu->addAction(icon("document-new", QStyle::SP_FileIcon), "New...", this, &MachinesWindow::new_machine);
    menu->addAction("Add from Settings File...", this, &MachinesWindow::add_from_file);
    menu->addSeparator();
    settings_ = menu->addAction(icon("preferences-system", QStyle::SP_FileDialogDetailedView), "Settings...", this, [this] { open_settings(0); });
    copy_ = menu->addAction(icon("edit-copy", QStyle::SP_FileDialogNewFolder), "Copy...", this, &MachinesWindow::copy);
    delete_ = menu->addAction(icon("edit-delete", QStyle::SP_TrashIcon), "Delete...", this, &MachinesWindow::remove);
    menu->addSeparator();
    start_ = menu->addAction(icon("media-playback-start", QStyle::SP_MediaPlay), "Start", this, &MachinesWindow::start);
    close_ = menu->addAction("Shut Down...", this, [this] { machine_->close(); });
    menu->addSeparator();
    menu->addAction("Quit", this, &QWidget::close);
    bar->addActions({make, settings_, copy_, delete_});
    bar->addSeparator();
    bar->addAction(start_);
    list_->addActions({start_, close_, settings_, copy_, delete_});
    menuBar()->addMenu("Help")->addAction("About Violetbox", this, [this] { show_about(this, options_.log_file); });

    connect(list_, &QListWidget::itemSelectionChanged, this, &MachinesWindow::show_selection);
    connect(list_, &QListWidget::itemActivated, this, &MachinesWindow::start);
    connect(details_, &QLabel::linkActivated, this, [this](const QString& page) { open_settings(page.toInt()); });
    connect(&preview_timer_, &QTimer::timeout, this, &MachinesWindow::show_preview);
    preview_timer_.start(1000);
    resize(960, 640);

    // The machine whose settings changed last is the one used last.
    QString last;
    QDateTime newest;
    for (const std::string& name : machine_names())
        if (const QDateTime changed = QFileInfo(str(machine_file(name))).lastModified(); !newest.isValid() || changed > newest)
            newest = changed, last = str(name);
    fill(last);
    list_->setFocus();
}

void MachinesWindow::next_disc() {
    if (machine_) machine_->next_disc();
}

void MachinesWindow::finish() {
    if (machine_) machine_->finish();
}

// A machine that runs goes on; the program then ends with it.
void MachinesWindow::closeEvent(QCloseEvent* event) {
    event->accept();
    if (running_.isEmpty()) QApplication::quit();
}

QString MachinesWindow::selected() const {
    const auto items = list_->selectedItems();
    return items.isEmpty() ? QString() : items.first()->text();
}

void MachinesWindow::fill(const QString& select) {
    const QSignalBlocker quiet(list_);
    list_->clear();
    for (const std::string& name : machine_names()) {
        Settings s;
        std::string error;
        load_settings(machine_file(name), s, error);  // an unreadable one says so when it is selected
        auto* item = new QListWidgetItem(machine_icon(s), str(name), list_);
        item->setData(MachineDelegate::kState, running(str(name)) ? "Running" : "Powered off");
        if (item->text() == select) list_->setCurrentItem(item);
    }
    show_selection();
}

void MachinesWindow::show_selection() {
    const QString name = selected();
    const bool any = !name.isEmpty(), on = running(name);
    settings_->setEnabled(any);
    for (QAction* a : {copy_, delete_}) a->setEnabled(any && !on);
    start_->setText(on ? "Show" : "Start");
    start_->setEnabled(any && (on || running_.isEmpty()));
    start_->setToolTip(any && !start_->isEnabled() ? "One machine runs at a time: \"" + running_ + "\" is on" : start_->text());
    close_->setEnabled(on);
    preview_->setVisible(any);
    show_preview();
    Settings s;
    std::string error;
    if (!any) details_->setText(list_->count() ? QString("Select a machine on the left.") : QString("<h3>Welcome to Violetbox</h3><p>There is no machine yet. <b>New</b> makes one.</p>"));
    else if (load_settings(machine_file(name.toStdString()), s, error)) details_->setText(details_text(name, s));
    else details_->setText(str(error).toHtmlEscaped());
}

void MachinesWindow::show_preview() {
    const QString name = selected();
    const QImage picture = running(name) ? machine_->picture() : QImage();
    if (picture.isNull()) preview_->setText(running(name) ? "No picture" : "Powered off");
    else preview_->setPixmap(QPixmap::fromImage(picture.scaled(preview_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
}

void MachinesWindow::warn(const QString& text) { QMessageBox::warning(this, "Violetbox", text); }

void MachinesWindow::new_machine() {
    NewMachineDialog dialog(this);
    if (dialog.exec() == QDialog::Accepted) fill(dialog.name());
}

void MachinesWindow::add_from_file() {
    const QString f = QFileDialog::getOpenFileName(this, "Add from Settings File", QDir::homePath(), SettingsDialog::kSettingsFilter);
    if (f.isEmpty()) return;
    Settings s;
    std::string error;
    const std::string name = free_machine_name(QFileInfo(f).completeBaseName().toStdString());
    if (load_settings(f.toStdString(), s, error) && check_files_unshared(s, {}, error) && add_machine(name, s, error)) fill(str(name));
    else warn("No machine was added:\n\n" + str(error));
}

void MachinesWindow::copy() {
    const QString from = selected();
    Settings s;
    std::string error;
    if (from.isEmpty()) return;
    if (!load_settings(machine_file(from.toStdString()), s, error)) return warn(str(error));

    QDialog dialog(this);
    dialog.setWindowTitle("Copy \"" + from + "\"");
    auto* form = new QFormLayout(&dialog);
    auto* name = new QLineEdit(str(free_machine_name((from + " copy").toStdString())));
    name->setMinimumWidth(320);
    form->addRow("Name of the copy", name);
    auto* disk = new QCheckBox(s.disk.empty() ? QString("Copy the hard disk") : "Copy the hard disk (" + size_text(s.disk) + ")");
    disk->setChecked(!s.disk.empty());
    disk->setEnabled(!s.disk.empty());
    form->addRow(disk);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("Copy");
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        std::string why;
        const std::string to = name->text().trimmed().toStdString();
        if (!check_machine_name(to, why)) warn(str(why));
        else if (machine_exists(to)) warn("There already is a machine named \"" + str(to) + "\".");
        else dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted) return;

    const std::string to = name->text().trimmed().toStdString();
    const bool with_disk = disk->isChecked();
    QProgressDialog progress("Copying \"" + from + "\"...", "Cancel", 0, 1000, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setAutoReset(false);
    progress.setAutoClose(false);
    std::atomic<int> done{0};
    std::atomic<bool> stop{false};
    bool ok = false;
    std::thread worker([&] {
        ok = copy_machine(from.toStdString(), to, with_disk, [&](double part) {
            done = static_cast<int>(part * 1000);
            return !stop;
        }, error);
        QMetaObject::invokeMethod(&progress, [&progress] { progress.accept(); }, Qt::QueuedConnection);
    });
    QTimer timer;
    connect(&timer, &QTimer::timeout, &progress, [&] { progress.setValue(done); });
    timer.start(100);
    progress.exec();
    timer.stop();
    stop = true;  // unless it is through
    worker.join();
    if (ok) fill(str(to));
    else if (!error.empty()) warn("The machine was not copied:\n\n" + str(error));
}

void MachinesWindow::remove() {
    const QString name = selected();
    if (name.isEmpty()) return;
    std::string error;
    if (!check_not_in_use(name.toStdString(), error)) return warn(str(error));
    const std::vector<std::string> files = own_files(name.toStdString());
    QMessageBox box(QMessageBox::Question, "Violetbox", "Delete the machine \"" + name + "\"?", QMessageBox::Cancel, this);
    QString text = "Its settings go to the trash.";
    if (!files.empty()) {
        text += " Its files are kept, unless you choose otherwise:\n";
        for (const std::string& f : files) text += "\n" + str(f) + " (" + size_text(f) + ")";
    }
    box.setInformativeText(text);
    QCheckBox* with_files = nullptr;
    if (!files.empty()) box.setCheckBox(with_files = new QCheckBox("Move these files to the trash too"));
    const QPushButton* yes = box.addButton("Delete", QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != yes) return;
    if (!QFile::moveToTrash(str(machine_file(name.toStdString())))) return warn("The settings cannot be moved to the trash; nothing was deleted.");
    QString kept;
    if (with_files && with_files->isChecked())
        for (const std::string& f : files)
            if (!QFile::moveToTrash(str(f))) kept += "\n" + str(f);
    fill({});
    if (!kept.isEmpty()) warn("These files cannot be moved to the trash and are still there:\n" + kept);
}

void MachinesWindow::open_settings(int page) {
    const std::string name = selected().toStdString();
    Settings s;
    std::string error;
    if (name.empty()) return;
    if (running(str(name))) return machine_->open_settings(page);
    if (!check_not_in_use(name, error)) return warn(str(error));
    if (!load_settings(machine_file(name), s, error)) return warn(str(error));
    SettingsDialog dialog(s, false, str(machine_file(name)), this);
    dialog.show_page(page);
    if (dialog.exec() != QDialog::Accepted) return;
    const std::string now = dialog.name().toStdString();
    const bool saved = rename_machine(name, now, error) && save_settings(machine_file(now), dialog.settings(), error);
    fill(str(machine_exists(now) ? now : name));
    if (!saved) warn("The settings could not be saved:\n\n" + str(error));
    else if (dialog.power_on()) start();
}

void MachinesWindow::start() {
    const std::string name = selected().toStdString();
    Settings s;
    std::string error;
    if (name.empty()) return;
    if (running(str(name))) {
        machine_->setWindowState(machine_->windowState() & ~Qt::WindowMinimized);
        machine_->raise();
        return machine_->activateWindow();
    }
    if (!running_.isEmpty()) return warn("One machine runs at a time: \"" + running_ + "\" is on.");
    if (!load_settings(machine_file(name), s, error)) return warn(str(error));
    WindowOptions options = options_;
    options.settings_file = machine_file(name);
    machine_ = std::make_unique<MainWindow>(std::move(s), options);
    connect(machine_.get(), &MainWindow::saved, this, [this] { fill(selected()); });
    connect(machine_.get(), &MainWindow::closed, this, [this] {
        running_.clear();
        fill(selected());
        if (!isVisible()) QApplication::quit();
    });
    running_ = str(name);
    fill(running_);
    machine_->start();
}

// --- A new machine -------------------------------------------------------------

NewMachineDialog::NewMachineDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("New Machine");
    auto* form = new QFormLayout(this);
    form->addRow("Name", name_ = new QLineEdit(str(free_machine_name("New machine"))));
    name_->selectAll();
    form->addRow("Machine", machine_ = new QComboBox);
    for (const Platform& p : platforms()) machine_->addItem(p.label, QString(p.id));

    disk_ = new QComboBox;
    disk_->addItem("New and empty", "new");
    disk_->addItem("An existing image", "file");
    disk_->addItem("None", "none");
    form->addRow("Hard disk", disk_);
    form->addRow("Size", disk_size_ = new QComboBox);
    SettingsDialog::add_disk_sizes(disk_size_);
    const auto with_button = [this](QLineEdit* edit, auto slot) {
        auto* w = new QWidget;
        auto* l = new QHBoxLayout(w);
        l->setContentsMargins(0, 0, 0, 0);
        l->addWidget(edit, 1);
        auto* b = new QPushButton("Browse...");
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, slot);
        l->addWidget(b);
        return w;
    };
    form->addRow("Image", disk_file_row_ = with_button(disk_file_ = new QLineEdit, [this] { choose_disk(); }));
    nvram_ = new QLineEdit;
    nvram_->setPlaceholderText("Empty: a new one");
    form->addRow("NVRAM", with_button(nvram_, [this] {
        const QString f = QFileDialog::getOpenFileName(this, "NVRAM", SettingsDialog::start_folder(nvram_->text(), "nvram"), SettingsDialog::kNvramFilter);
        if (!f.isEmpty()) nvram_->setText(f);
    }));
    auto* note = new QLabel("Processor, memory, graphics and the rest are in the machine's settings.");
    form->addRow(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &NewMachineDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    form->addRow(buttons);
    connect(disk_, &QComboBox::currentIndexChanged, this, &NewMachineDialog::show_disk);
    connect(disk_, &QComboBox::currentIndexChanged, this, &NewMachineDialog::suggest_nvram);
    connect(disk_file_, &QLineEdit::textChanged, this, &NewMachineDialog::suggest_nvram);
    show_disk();
    resize(560, sizeHint().height());
}

QString NewMachineDialog::name() const { return name_->text().trimmed(); }

void NewMachineDialog::show_disk() {
    auto* form = static_cast<QFormLayout*>(layout());
    form->setRowVisible(disk_size_, disk_->currentData() == "new");
    form->setRowVisible(disk_file_row_, disk_->currentData() == "file");
}

void NewMachineDialog::choose_disk() {
    const QString f = QFileDialog::getOpenFileName(this, "Hard Disk", SettingsDialog::start_folder(disk_file_->text(), "diskImages"), SettingsDialog::kDiskFilter);
    if (!f.isEmpty()) disk_file_->setText(f);
}

// The NVRAM that belongs to an existing disk often lies beside it. One the
// user chose stays.
void NewMachineDialog::suggest_nvram() {
    const bool own = nvram_->text() != suggested_nvram_;
    const QFileInfo disk(disk_file_->text().trimmed()), beside(disk.dir().filePath("nvram"));
    suggested_nvram_ = disk_->currentData() == "file" && disk.isFile() && beside.isFile() ? beside.filePath() : QString();
    if (!own) nvram_->setText(suggested_nvram_);
}

void NewMachineDialog::accept() {
    Settings s = new_machine_settings();
    s.machine = machine_->currentData().toString().toStdString();
    make_consistent(s, true);
    s.nvram = nvram_->text().trimmed().toStdString();
    const QString disk = disk_->currentData().toString();
    if (disk == "file") s.disk = disk_file_->text().trimmed().toStdString();
    std::string error;
    if (disk == "file" && !QFileInfo(disk_file_->text().trimmed()).isFile()) error = "Choose the image of the hard disk.";
    else if (check_files_unshared(s, {}, error) &&
             create_machine(name().toStdString(), s, disk == "new" ? disk_size_->currentData().toULongLong() << 20 : 0, error))
        return QDialog::accept();
    QMessageBox::warning(this, "Violetbox", str(error));
}

}  // namespace vb::app
