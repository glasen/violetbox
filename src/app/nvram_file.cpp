// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/nvram_file.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QList>
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace vb::app {

namespace {

constexpr const char* kFormat = "violetbox-nvram";
constexpr std::size_t kLongest = 65536;  // of a file; the longest there are have about 11 KB

// What the contents are: the Indy's clock chip, with the PROM's settings in
// it; the Indigo2's settings (a chip of their own), then its clock chip; the
// Onyx's NVRAM; the Indigo's settings, laid out unlike the later machines'.
constexpr std::size_t kClockChip = 8192, kSettings = 256, kSettingsInClockChip = 0x40, kOnyx = 4096, kIndigo = 256;

std::size_t size_for(const Platform& p) {
    switch (p.family) {
        case Family::IP12: return kIndigo;
        case Family::IP19: return kOnyx;
        default: return ip22::full_house(p.board) ? kSettings + kClockChip : kClockChip;
    }
}

QByteArray checksum(const QByteArray& data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex(); }

}  // namespace

bool read_nvram(const std::string& path, const Platform& machine, std::vector<u8>& image, std::string& error) {
    image.clear();
    std::ifstream f(path, std::ios::binary);
    QByteArray file(kLongest, '\0');
    f.read(file.data(), file.size());
    if (f.bad() || !f.is_open()) {
        error = "The NVRAM " + path + " cannot be read.";
        return false;
    }
    file.truncate(f.gcount());

    const Platform* from = nullptr;
    QByteArray data;
    if (!file.contains(kFormat)) {
        error = path + " is not an NVRAM file.";
        return false;
    }
    QByteArray sum;
    for (const QByteArray& line : file.split('\n')) {
        const qsizetype eq = line.indexOf('=');
        const QByteArray key = line.first(std::max<qsizetype>(eq, 0)), value = line.sliced(eq + 1).trimmed();
        if (key == "machine") from = find_platform(value.toStdString());
        else if (key == "sha256") sum = value;
        else if (key == "data") data = QByteArray::fromBase64(value);
    }
    if (!from || sum != checksum(data) || (!data.isEmpty() && static_cast<std::size_t>(data.size()) != size_for(*from))) {
        error = "The NVRAM " + path + " is damaged. Choose another or make a new one.";
        return false;
    }
    if (data.isEmpty()) return true;
    if (from->family != machine.family) {
        error = "The NVRAM " + path + " is from an " + from->name + ", whose settings this machine cannot use. Choose another or make a new one.";
        return false;
    }
    image.assign(data.begin(), data.end());
    if (image.size() == size_for(machine)) return true;
    if (size_for(machine) == kClockChip) {  // the Indigo2's for an Indy
        std::copy_n(data.begin(), kSettings, image.begin() + kSettings + kSettingsInClockChip);
        image.erase(image.begin(), image.begin() + kSettings);
    } else {
        const auto settings = data.begin() + kSettingsInClockChip;
        image.insert(image.begin(), settings, settings + kSettings);
    }
    return true;
}

bool write_nvram(const std::string& path, const Platform& machine, const std::vector<u8>& image) {
    const QByteArray data(reinterpret_cast<const char*>(image.data()), static_cast<qsizetype>(image.size()));
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << "# Violetbox NVRAM\nformat=" << kFormat << "\nmachine=" << machine.id << "\nsha256=" << checksum(data).constData()
      << "\ndata=" << data.toBase64().constData() << "\n";
    f.close();
    return !f.fail();
}

bool create_nvram(const std::string& path, const Platform& machine, std::string& error) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) error = path + " already exists";
    else if (!write_nvram(path, machine, {})) error = "cannot create " + path;
    else return true;
    return false;
}

}  // namespace vb::app
