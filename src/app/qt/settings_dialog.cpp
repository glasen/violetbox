// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/qt/settings_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

#include "app/proms.h"
#include "app/session.h"
#include "cpu/r4000/r4000.h"
#include "net/slirp_backend.h"
#include "net/tap_backend.h"

namespace sg::app {

namespace {

constexpr const char* kNvramFilter = "NVRAM images (*.bin *.nvram *.nvr);;All files (*)";
constexpr const char* kDiskFilter = "Disk images (*.img *.raw *.dsk *.hd *.hdd);;All files (*)";

QString str(const std::string& s) { return QString::fromStdString(s); }

QLabel* hint(const QString& text) {
    auto* l = new QLabel(text);
    l->setWordWrap(true);
    // Paler than the rest, but still easy to read on light and dark themes.
    QPalette pal = l->palette();
    QColor c = pal.color(QPalette::WindowText);
    c.setAlphaF(0.7f);
    pal.setColor(QPalette::WindowText, c);
    l->setPalette(pal);
    return l;
}

QWidget* row(std::initializer_list<QWidget*> widgets) {
    auto* w = new QWidget;
    auto* l = new QHBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    for (QWidget* x : widgets) l->addWidget(x, qobject_cast<QLineEdit*>(x) ? 1 : 0);
    return w;
}

void select(QComboBox* box, const QVariant& data) { box->setCurrentIndex(std::max(0, box->findData(data))); }

}  // namespace

QString SettingsDialog::start_folder(const QString& current, const char* folder) {
    if (!current.isEmpty()) return QFileInfo(current).absolutePath();
    const QString dir = QDir(str(user_data_folder())).filePath(folder);
    return QDir(dir).exists() ? dir : QDir::homePath();
}

SettingsDialog::SettingsDialog(const Settings& settings, bool running, const QString& saved_to, QWidget* parent)
    : QDialog(parent), edit_(settings), running_(running) {
    make_consistent(edit_, false);
    setWindowTitle("Settings");
    auto* layout = new QVBoxLayout(this);
    if (running) layout->addWidget(new QLabel("<b>The machine is on: changes take effect at the next power-on.</b>"));
    tabs_ = new QTabWidget;
    tabs_->addTab(machine_page(), "Machine");
    tabs_->addTab(storage_page(), "Storage");
    tabs_->addTab(network_page(), "Network");
    tabs_->addTab(performance_page(), "Performance");
    tabs_->addTab(sound_mouse_page(), "Sound and Mouse");
    layout->addWidget(tabs_);
    layout->addWidget(hint("Saved to " + saved_to));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    if (!running) {
        auto* start = buttons->addButton("OK and Power On", QDialogButtonBox::AcceptRole);
        connect(start, &QPushButton::clicked, this, [this] { power_on_ = true; });
    }
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    fill_machine();
    show_network();
    resize(640, 560);
}

// --- Machine -------------------------------------------------------------------

QWidget* SettingsDialog::machine_page() {
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    machine_ = new QComboBox;
    for (const auto& p : platforms()) machine_->addItem(p.label, QString(p.id));
    form->addRow("Machine", machine_);
    form->addRow("Processor", cpu_ = new QComboBox);
    form->addRow("Clock", clock_ = new QComboBox);
    form->addRow("Processors", processors_ = new QComboBox);
    processors_->setToolTip("Each busy one takes a core of this computer. A single program is\nno faster with several; several programs at once are.");
    form->addRow("Memory", memory_ = new QComboBox);
    form->addRow("Graphics", graphics_ = new QComboBox);
    graphics_gpu_ = new QCheckBox("Draw 3D graphics on this computer's graphics card");
    graphics_gpu_->setToolTip("With Vulkan. A colour may differ by a step here and there from what\n"
                              "the processor draws. Without a suitable card the processor draws as before.");
    connect(graphics_gpu_, &QCheckBox::clicked, this, [this](bool on) {
        edit_.graphics_gpu.reset();
        if (on != edit_.gpu_usual()) edit_.graphics_gpu = on;
    });
    form->addRow(QString(), graphics_gpu_);
    console_ = new QComboBox;
    console_->addItem("As the NVRAM has it", "");
    console_->addItem("Graphics screen and keyboard", "graphics");
    console_->addItem("Serial port 1", "serial");
    console_->setToolTip("Where the PROM and the system show their console, written to the NVRAM at power-on.\n"
                         "A new NVRAM takes it from the second power-on, once the PROM has set it up.");
    select(console_, str(edit_.console));
    form->addRow("Console", console_);
    prom_ = new QLabel;
    prom_->setWordWrap(true);
    notes_ = hint({});
    form->addRow("Boot PROM", prom_);
    form->addRow(notes_);

    connect(machine_, &QComboBox::activated, this, [this] {
        edit_.machine = machine_->currentData().toString().toStdString();
        make_consistent(edit_, true);
        fill_machine();
    });
    connect(cpu_, &QComboBox::activated, this, [this] {
        edit_.cpu = cpu_->currentData().toString().toStdString();
        make_consistent(edit_, true);
        fill_machine();
    });
    connect(clock_, &QComboBox::activated, this, [this] {
        edit_.cpu_mhz = clock_->currentData().toDouble();
        fill_machine();
    });
    connect(processors_, &QComboBox::activated, this, [this] {
        edit_.processors = processors_->currentData().toUInt();
        fill_machine();
    });
    connect(memory_, &QComboBox::activated, this, [this] {
        edit_.ram_mb = memory_->currentData().toUInt();
        fill_machine();
    });
    connect(graphics_, &QComboBox::activated, this, [this] {
        edit_.graphics_board = graphics_->currentData().toString().toStdString();
        fill_machine();
    });
    return page;
}

// Each choice limits the next: the machine the processors, memory sizes and
// graphics boards, the processor its clocks.
void SettingsDialog::fill_machine() {
    const Platform& platform = platform_of(edit_);
    select(machine_, str(edit_.machine));
    cpu_->clear();
    for (const auto& m : cpu_models())
        if (m.fits(platform)) cpu_->addItem(m.label, QString(m.id));
    select(cpu_, str(edit_.cpu));
    const CpuModel* model = find_cpu_model(edit_.cpu);
    clock_->clear();
    if (model)
        for (double mhz : model->clocks(platform)) clock_->addItem(QString("%1 MHz").arg(mhz, 0, 'f', 0), mhz);
    if (clock_->findData(edit_.cpu_mhz) < 0) clock_->addItem(QString("%1 MHz").arg(edit_.cpu_mhz, 0, 'f', 0), edit_.cpu_mhz);
    select(clock_, edit_.cpu_mhz);
    processors_->clear();
    for (unsigned n : platform.processors) processors_->addItem(QString::number(n), n);
    select(processors_, edit_.processors);
    static_cast<QFormLayout*>(processors_->parentWidget()->layout())->setRowVisible(processors_, platform.processors.size() > 1);
    memory_->clear();
    for (unsigned mb : platform.ram_sizes()) memory_->addItem(QString("%1 MB").arg(mb), mb);
    select(memory_, edit_.ram_mb);

    graphics_->clear();
    for (const char* id : platform.graphics) graphics_->addItem(find_graphics_model(id)->label, QString(id));
    select(graphics_, str(edit_.graphics_board));
    graphics_gpu_->setVisible(is_impact(edit_.graphics_board) || edit_.graphics_board == "re2");
    graphics_gpu_->setChecked(edit_.gpu_draws());
    show_prom();
}

void SettingsDialog::show_prom() {
    PromImage p;
    std::string error;
    if (select_prom(edit_, p, error))
        prom_->setText(QString("%1 (version %2)").arg(QFileInfo(str(p.path)).fileName(), str(p.version)));
    else
        prom_->setText("<font color=\"#c04000\">" + str(error).toHtmlEscaped() + "</font>");
    QStringList notes;
    for (const std::string& n : configuration_notes(edit_)) notes << str(n);
    notes_->setText(notes.join("\n\n"));
}

// --- Storage -------------------------------------------------------------------

QWidget* SettingsDialog::storage_page() {
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    auto button = [this](const char* text, auto action) {
        auto* b = new QPushButton(text);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, action);
        return b;
    };

    prom_dir_ = new QLineEdit(str(edit_.prom_dir));
    prom_dir_->setPlaceholderText(str(prom_folder(Settings{})));
    connect(prom_dir_, &QLineEdit::textChanged, this, [this](const QString& t) {
        edit_.prom_dir = t.toStdString();
        show_prom();
    });
    form->addRow("ROM folder", row({prom_dir_, button("Browse...", [this] {
        const QString d = QFileDialog::getExistingDirectory(this, "PROM Folder",
                                                            prom_dir_->text().isEmpty() ? start_folder({}, "roms") : prom_dir_->text());
        if (!d.isEmpty()) prom_dir_->setText(d);
    })}));

    nvram_ = new QLineEdit(str(edit_.nvram));
    form->addRow("NVRAM", row({nvram_, button("Browse...", [this] {
        const QString f = QFileDialog::getOpenFileName(this, "NVRAM", start_folder(nvram_->text(), "nvram"), kNvramFilter);
        if (!f.isEmpty()) nvram_->setText(f);
    }), button("New...", [this] { new_nvram(); })}));
    form->addRow(QString(), hint("Holds the PROM's settings; saved whenever the system changes them."));

    disk_ = new QLineEdit(str(edit_.disk));
    form->addRow("Hard disk (ID 1)", row({disk_, button("Browse...", [this] {
        const QString f = QFileDialog::getOpenFileName(this, "Hard Disk", start_folder(disk_->text(), "diskImages"), kDiskFilter);
        if (!f.isEmpty()) disk_->setText(f);
    }), button("New...", [this] { new_disk(); })}));
    disk_size_ = new QComboBox;
    for (int mb : {512, 1024, 2048, 4096, 8192, 16384, 32768})
        disk_size_->addItem(mb < 1024 ? QString("%1 MB").arg(mb) : QString("%1 GB").arg(mb / 1024), mb);
    select(disk_size_, 4096);
    form->addRow("Size of a new disk", disk_size_);

    discs_ = new QListWidget;
    discs_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    for (const auto& c : edit_.cdroms) discs_->addItem(str(c));
    auto* controls = row({button("Add...", [this] { add_disc(); }),
                          button("Remove", [this] { delete discs_->takeItem(discs_->currentRow()); }),
                          button("Up", [this] { move_disc(-1); }), button("Down", [this] { move_disc(1); })});
    discs_->setEnabled(!running_);
    controls->setEnabled(!running_);
    form->addRow("CD-ROMs (ID 4)", discs_);
    form->addRow(QString(), controls);
    form->addRow(QString(), hint(running_ ? "While the machine is on, change discs from the Media menu."
                                          : "The first disc is in the drive at power-on; ejecting it moves on to the next."));
    return page;
}

void SettingsDialog::add_disc() {
    const QString last = discs_->count() ? discs_->item(discs_->count() - 1)->text() : QString();
    discs_->addItems(QFileDialog::getOpenFileNames(this, "Add CD-ROMs", start_folder(last, "diskImages"), kDiscFilter));
}

void SettingsDialog::move_disc(int by) {
    const int from = discs_->currentRow(), to = from + by;
    if (from < 0 || to < 0 || to >= discs_->count()) return;
    discs_->insertItem(to, discs_->takeItem(from));
    discs_->setCurrentRow(to);
}

void SettingsDialog::new_nvram() {
    const QString f = QFileDialog::getSaveFileName(this, "New NVRAM", start_folder(nvram_->text(), "nvram"), kNvramFilter, nullptr,
                                                   QFileDialog::DontConfirmOverwrite);
    if (f.isEmpty()) return;
    std::string error;
    if (create_blank_image(f.toStdString(), kNvramBytes, error)) nvram_->setText(f);
    else QMessageBox::warning(this, "SiliconGhostImproved", "No new NVRAM was made:\n\n" + str(error));
}

void SettingsDialog::new_disk() {
    const QString f = QFileDialog::getSaveFileName(this, "New Hard Disk", start_folder(disk_->text(), "diskImages"), kDiskFilter,
                                                   nullptr, QFileDialog::DontConfirmOverwrite);
    if (f.isEmpty()) return;
    std::string error;
    if (create_blank_image(f.toStdString(), disk_size_->currentData().toULongLong() << 20, error)) disk_->setText(f);
    else QMessageBox::warning(this, "SiliconGhostImproved", "No new disk was made:\n\n" + str(error));
}

// --- Network -------------------------------------------------------------------

QWidget* SettingsDialog::network_page() {
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    net_ = new QComboBox;
    if (net::slirp_available()) net_->addItem("Through this computer (NAT)", "user");
    if (net::tap_available()) net_->addItem("TAP interface", "tap");
    net_->addItem("Not connected", "none");
    const bool tap = edit_.net.rfind("tap:", 0) == 0;
    // A connection this build or host lacks shows as none.
    const int at = net_->findData(tap ? QString("tap") : str(edit_.net));
    net_->setCurrentIndex(at >= 0 ? at : net_->count() - 1);
    form->addRow("Connection", net_);
    tap_ = new QLineEdit(tap ? str(edit_.net.substr(4)) : QString());
    form->addRow(tap_label_ = new QLabel("TAP interface"), tap_);
    mac_ = new QLineEdit(edit_.mac ? str(mac_text(*edit_.mac)) : QString());
    mac_->setPlaceholderText("kept in the NVRAM");
    form->addRow("Ethernet address", mac_);

    forwards_box_ = new QWidget;
    auto* v = new QVBoxLayout(forwards_box_);
    v->setContentsMargins(0, 0, 0, 0);
    v->addWidget(new QLabel("Ports of this computer that lead to the machine (tcp:HOST:GUEST or udp:HOST:GUEST)"));
    forwards_ = new QListWidget;
    auto add = [this](const QString& text) {
        auto* item = new QListWidgetItem(text, forwards_);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        return item;
    };
    for (const auto& f : edit_.forwards) add(str(forward_text(f)));
    v->addWidget(forwards_);
    auto* plus = new QPushButton("Add");
    auto* minus = new QPushButton("Remove");
    plus->setAutoDefault(false);
    minus->setAutoDefault(false);
    connect(plus, &QPushButton::clicked, this, [this, add] {
        auto* item = add("tcp:2323:23");
        forwards_->setCurrentItem(item);
        forwards_->editItem(item);
    });
    connect(minus, &QPushButton::clicked, this, [this] { delete forwards_->takeItem(forwards_->currentRow()); });
    v->addWidget(row({plus, minus}), 0, Qt::AlignLeft);
    form->addRow(forwards_box_);

    share_box_ = new QWidget;
    auto* sv = new QVBoxLayout(share_box_);
    sv->setContentsMargins(0, 0, 0, 0);
    sv->addWidget(new QLabel("Folder of this computer shared with the machine (NFS)"));
    share_ = new QLineEdit(str(edit_.share));
    share_->setPlaceholderText("none");
    share_->setClearButtonEnabled(true);
    auto* browse = new QPushButton("Browse...");
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getExistingDirectory(this, "Folder to Share with the Machine",
                                                            share_->text().isEmpty() ? QDir::homePath() : share_->text());
        if (!f.isEmpty()) share_->setText(f);
    });
    sv->addWidget(row({share_, browse}));
    share_read_only_ = new QCheckBox("Read-only");
    share_read_only_->setChecked(edit_.share_read_only);
    sv->addWidget(share_read_only_);
    sv->addWidget(hint("In IRIX 6.5: /hosts/10.0.2.2/share. Or as root: mount 10.0.2.2:/share /mnt"));
    form->addRow(share_box_);

    net_help_ = new QLabel(
        "<p>To set the network up in IRIX, as root (until the next restart):</p>"
        "<pre>ifconfig ec0 10.0.2.15 netmask 255.255.255.0 up\n"
        "route add default 10.0.2.2 1\n"
        "echo nameserver 10.0.2.3 > /etc/resolv.conf</pre>"
        "<p>On IRIX 6.5 then also: <code>nsadmin restart</code></p>"
        "<p>NetBSD and OpenBSD set everything up by DHCP.</p>");
    net_help_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(net_help_);
    connect(net_, &QComboBox::currentIndexChanged, this, &SettingsDialog::show_network);
    return page;
}

void SettingsDialog::show_network() {
    const QString mode = net_->currentData().toString();
    tap_->setVisible(mode == "tap");
    tap_label_->setVisible(mode == "tap");
    forwards_box_->setVisible(mode == "user");
    net_help_->setVisible(mode == "user");
    share_box_->setVisible(mode == "user");
}

QString SettingsDialog::share_help() {
    return "<p>The machine sees the folder as <b>10.0.2.2:/share</b>. Its network must be set up (Settings, Network).</p>"
           "<p>IRIX 6.5 opens it by itself at <code>/hosts/10.0.2.2/share</code>.</p>"
           "<p>On any version that has NFS 3, as root:</p>"
           "<pre>mkdir /share\nmount 10.0.2.2:/share /share</pre>"
           "<p>(IRIX 5.3: <code>mount -t nfs3</code>, and <code>nfs3</code> below.)</p>"
           "<p>To have it there after every start, add this line to <code>/etc/fstab</code>:</p>"
           "<pre>10.0.2.2:/share /share nfs rw,bg 0 0</pre>"
           "<p>Another folder chosen here appears in the same place at once.</p>";
}

// --- The rest ------------------------------------------------------------------

QWidget* SettingsDialog::performance_page() {
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    timing_ = new QComboBox;
    timing_->addItem("Real time: the machine's clocks follow this computer's", static_cast<int>(Pacer::Mode::Realtime));
    timing_->addItem("Cycle: one cycle per instruction, reproducible", static_cast<int>(Pacer::Mode::Cycle));
    timing_->addItem("Maximum: as real time, with fast disk and network", static_cast<int>(Pacer::Mode::Max));
    if (edit_.timing == Pacer::Mode::Free) timing_->addItem("Free: no waiting, clocks run ahead", static_cast<int>(Pacer::Mode::Free));
    select(timing_, static_cast<int>(edit_.timing));
    form->addRow("Timing", timing_);
    auto check = [form](const char* text, bool on) {
        auto* c = new QCheckBox(text);
        c->setChecked(on);
        form->addRow(QString(), c);
        return c;
    };
    idle_ = check("Skip idle loops", edit_.idle_skip);
    scsi_ = check("Quick SCSI scan", edit_.quick_scsi_scan);
    scsi_->setToolTip("Absent SCSI devices answer at once instead of after the controller's timeout");
    jit_ = check("Recompiler (JIT)", edit_.jit);
    jit_->setEnabled(mips::R4000::jit_available());
    cache_ = check("Block cache (decode code once)", edit_.block_cache);
    log_ = new QComboBox;
    for (const char* l : {"error", "warn", "info", "debug", "trace"}) log_->addItem(l, QString(l));
    select(log_, str(edit_.log));
    form->addRow("Messages in the log", log_);
    look_ = new QComboBox;
    look_->addItem("As on IRIX", "irix");
    look_->addItem("As this computer's other windows", "native");
    look_->setToolTip("Takes effect when SiliconGhostImproved is next started");
    select(look_, str(edit_.look));
    form->addRow("Look of the window", look_);
    form->addRow(QString(), hint("A new look appears when SiliconGhostImproved is next started."));
    return page;
}

QWidget* SettingsDialog::sound_mouse_page() {
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    audio_ = new QCheckBox("Play the machine's sound");
    audio_->setChecked(edit_.audio);
    form->addRow("Sound", audio_);
    audio_in_ = new QCheckBox("Let the machine record from this computer's audio input");
    audio_in_->setChecked(edit_.audio_in);
    form->addRow(QString(), audio_in_);
    wheel_ = new QComboBox;
    wheel_->addItem("Wheel only", "off");
    wheel_->addItem("As the Up and Down arrow keys", "arrows");
    wheel_->addItem("As Page Up and Page Down", "pages");
    select(wheel_, str(edit_.wheel_keys));
    form->addRow("Mouse wheel", wheel_);
    form->addRow(QString(), hint("IRIX's mouse driver knows no wheel, so there it can press keys instead."));
    return page;
}

bool SettingsDialog::read(QString& error) {
    edit_.console = console_->currentData().toString().toStdString();
    edit_.nvram = nvram_->text().toStdString();
    edit_.disk = disk_->text().toStdString();
    edit_.cdroms.clear();
    for (int i = 0; i < discs_->count(); ++i) edit_.cdroms.push_back(discs_->item(i)->text().toStdString());

    const QString mode = net_->currentData().toString();
    if (mode == "tap" && tap_->text().trimmed().isEmpty()) {
        error = "Enter the name of the TAP interface.";
        return false;
    }
    edit_.net = mode == "tap" ? "tap:" + tap_->text().trimmed().toStdString() : mode.toStdString();
    edit_.share = share_->text().trimmed().toStdString();
    edit_.share_read_only = share_read_only_->isChecked();
    edit_.mac.reset();
    if (const QString text = mac_->text().trimmed(); !text.isEmpty()) {
        std::array<u8, 6> mac{};
        if (!parse_mac(text.toStdString(), mac)) {
            error = "The Ethernet address should look like 08:00:69:0c:5e:01.";
            return false;
        }
        edit_.mac = mac;
    }
    edit_.forwards.clear();
    for (int i = 0; i < forwards_->count(); ++i) {
        const QString text = forwards_->item(i)->text().trimmed();
        net::PortForward f;
        if (text.isEmpty()) continue;
        if (!parse_forward(text.toStdString(), f)) {
            error = "The port \"" + text + "\" should look like tcp:2323:23.";
            return false;
        }
        edit_.forwards.push_back(f);
    }
    edit_.timing = static_cast<Pacer::Mode>(timing_->currentData().toInt());
    edit_.idle_skip = idle_->isChecked();
    edit_.quick_scsi_scan = scsi_->isChecked();
    edit_.jit = jit_->isChecked();
    edit_.block_cache = cache_->isChecked();
    edit_.look = look_->currentData().toString().toStdString();
    edit_.log = log_->currentData().toString().toStdString();
    edit_.audio = audio_->isChecked();
    edit_.audio_in = audio_in_->isChecked();
    edit_.wheel_keys = wheel_->currentData().toString().toStdString();
    return true;
}

void SettingsDialog::accept() {
    QString error;
    if (!read(error)) {
        power_on_ = false;
        tabs_->setCurrentIndex(2);
        QMessageBox::warning(this, "SiliconGhostImproved", error);
        return;
    }
    QDialog::accept();
}

}  // namespace sg::app
