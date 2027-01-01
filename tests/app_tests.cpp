// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

#include "app/machines.h"
#include "app/nvram_file.h"
#include "app/options.h"
#include "app/proms.h"
#include "app/session.h"
#include "app/settings.h"
#include "app/terminal.h"
#include "devices/scsi_disk.h"
#include "test.h"

// String equality, printing both sides when they differ.
#define CHECK_STR(a, b)                                                                                 \
    do {                                                                                                \
        const std::string va_ = (a), vb_ = (b);                                                         \
        if (va_ != vb_) {                                                                               \
            std::fprintf(stderr, "  %s:%d: %s == %s failed (\"%s\" vs \"%s\")\n", __FILE__, __LINE__, #a, #b, \
                         va_.c_str(), vb_.c_str());                                                     \
            ++::vb::test::failures();                                                                   \
        }                                                                                               \
    } while (0)

using namespace vb;
using vb::app::Terminal;

namespace {

std::string row(const Terminal& t, int r) {
    std::string s;
    for (int c = 0; c < Terminal::kCols; ++c) s += t.at(r, c).ch;
    s.erase(s.find_last_not_of(' ') + 1);
    return s;
}

std::string temp_path(const char* name) { return (std::filesystem::temp_directory_path() / name).string(); }

}  // namespace

TEST(terminal_text_wraps_and_scrolls_into_history) {
    Terminal t(100);
    t.feed("hello\r\nworld");
    CHECK_STR(row(t, 0), std::string("hello"));
    CHECK_STR(row(t, 1), std::string("world"));
    CHECK_EQ(t.cursor_row(), 1);
    CHECK_EQ(t.cursor_col(), 5);
    // 80 columns fill the line; the wrap happens only with the next character.
    t.feed("\r\n" + std::string(80, 'x'));
    CHECK_EQ(t.cursor_row(), 2);
    t.feed("y");
    CHECK_EQ(t.cursor_row(), 3);
    CHECK_STR(row(t, 3), std::string("y"));
    for (int i = 0; i < 30; ++i) t.feed("\r\nline " + std::to_string(i));
    CHECK_STR(row(t, Terminal::kRows - 1), std::string("line 29"));
    CHECK_EQ(t.scrollback().size(), 10u);  // 34 lines on a 24-line screen
    std::string first;
    for (const auto& cell : t.scrollback().front()) first += cell.ch;
    CHECK(first.rfind("hello", 0) == 0);
}

TEST(terminal_cursor_addressing_and_erasing) {
    Terminal t;
    t.feed("abcdefgh\x1B[1;3H");  // row 1, column 3
    CHECK_EQ(t.cursor_col(), 2);
    t.feed("\x1B[K");  // erase to end of line
    CHECK_STR(row(t, 0), std::string("ab"));
    t.feed("\x1B[5;10HX\x1B[2A\x1B[3DY");
    CHECK_EQ(t.at(4, 9).ch, 'X');
    CHECK_EQ(t.at(2, 7).ch, 'Y');
    t.feed("\x1B[2J");
    CHECK_STR(row(t, 4), std::string());
    t.feed("\x1B[H12345\x1B[1;2H\x1B[2P");  // delete two characters
    CHECK_STR(row(t, 0), std::string("145"));
    t.feed("\x1B[@Z");  // insert one, then type into it
    CHECK_STR(row(t, 0), std::string("1Z45"));
}

TEST(terminal_scroll_region_and_attributes) {
    Terminal t(50);
    for (int i = 1; i <= 24; ++i) t.feed("\x1B[" + std::to_string(i) + ";1Hrow" + std::to_string(i));
    t.feed("\x1B[5;10r\x1B[10;1H\n");  // scroll lines 5..10 up by one
    CHECK_STR(row(t, 3), std::string("row4"));
    CHECK_STR(row(t, 4), std::string("row6"));
    CHECK_STR(row(t, 9), std::string());
    CHECK_STR(row(t, 10), std::string("row11"));
    CHECK(t.scrollback().empty());  // a region scroll keeps no history
    t.feed("\x1B[r\x1B[1;1H\x1B[1;7mB\x1B[0mN");
    CHECK_EQ(t.at(0, 0).attr, Terminal::kBold | Terminal::kReverse);
    CHECK_EQ(t.at(0, 1).attr, 0);
    t.feed("\x1B(0lqk\x1B(B");  // line drawing
    CHECK_STR(row(t, 0).substr(0, 5), std::string("BN+-+"));
}

TEST(terminal_reports_cursor_position) {
    Terminal t;
    std::string reply;
    t.set_reply([&](const std::string& s) { reply += s; });
    t.feed("\x1B[3;7H\x1B[6n");
    CHECK_STR(reply, std::string("\x1B[3;7R"));
}

TEST(settings_round_trip_and_validation) {
    app::Settings s;
    std::string error;
    CHECK(app::set_option(s, "cdrom", "a.iso", error));
    CHECK(app::set_option(s, "cdrom", "b.iso", error));
    CHECK(app::set_option(s, "cpu", "r4000sc", error));
    CHECK(app::set_option(s, "cpu_mhz", "175", error));
    CHECK(app::set_option(s, "ram_mb", "128", error));
    CHECK(app::set_option(s, "mac", "08:00:69:01:02:03", error));
    CHECK(app::set_option(s, "hostfwd", "tcp:2222:22", error));
    CHECK(app::set_option(s, "timing", "cycle", error));
    CHECK(app::set_option(s, "jit", "0", error));
    CHECK(app::set_option(s, "wheel_keys", "arrows", error));
    CHECK(!app::set_option(s, "wheel_keys", "1", error));
    CHECK(app::set_option(s, "console", "serial", error));
    CHECK(!app::set_option(s, "console", "d", error));
    CHECK(s.quick_scsi_scan);  // the default
    CHECK(app::set_option(s, "quick_scsi_scan", "0", error));
    CHECK(!app::set_option(s, "graphics_gpu", "0", error));  // there is no such choice
    CHECK(app::set_option(s, "share", "/some folder/x", error));
    CHECK(app::set_option(s, "share_read_only", "1", error));
    CHECK(!app::set_option(s, "ram_mb", "100", error));  // not a multiple of 16
    CHECK(!app::set_option(s, "cpu", "r12000", error));
    CHECK(!app::set_option(s, "hostfwd", "tcp:0:22", error));
    CHECK(!app::set_option(s, "colour", "blue", error));

    const std::string path = temp_path("vb_settings_test.ini");
    CHECK(app::save_settings(path, s, error));
    app::Settings loaded;
    CHECK(app::load_settings(path, loaded, error));
    CHECK_EQ(loaded.cdroms.size(), 2u);
    CHECK_STR(loaded.cdroms[1], std::string("b.iso"));
    CHECK_STR(loaded.cpu, std::string("r4000sc"));
    CHECK_EQ(loaded.cpu_mhz, 175.0);
    CHECK_EQ(loaded.ram_mb, 128u);
    CHECK(loaded.mac && (*loaded.mac)[5] == 3);
    CHECK_EQ(loaded.forwards.size(), 1u);
    CHECK_EQ(loaded.forwards[0].guest_port, 22);
    CHECK(loaded.timing == Pacer::Mode::Cycle);
    CHECK(!loaded.jit);
    CHECK_STR(loaded.wheel_keys, std::string("arrows"));
    CHECK_STR(loaded.console, std::string("serial"));
    CHECK(!loaded.quick_scsi_scan);
    CHECK_STR(loaded.share, std::string("/some folder/x"));
    CHECK(loaded.share_read_only);
    const auto config = loaded.indy_config();
    CHECK_EQ(config.prid, 0x0430u);
    CHECK_EQ(config.cpu_hz, 175.0e6);
    CHECK_EQ(config.console, 'd');
    std::filesystem::remove(path);
}

TEST(settings_platform_limits_processor_clock_and_memory) {
    // Only the modules each machine shipped with, at the clocks it shipped them.
    const app::Platform &indy = *app::find_platform("indy"), &teal = *app::find_platform("indigo2"),
                        &impact = *app::find_platform("indigo2-impact"), &r10k = *app::find_platform("indigo2-r10000");
    auto offered = [](const app::Platform& p) {
        std::string text;
        for (const auto& m : app::cpu_models())
            if (m.fits(p)) {
                text += std::string(text.empty() ? "" : " ") + m.id;
                for (double mhz : m.clocks(p)) text += " " + std::to_string(static_cast<int>(mhz));
            }
        return text;
    };
    CHECK_STR(offered(indy), std::string("r4400sc 100 150 175 200 r4000sc 100 r4000pc 100 r4600pc 100 133 r4600sc 133 "
                                         "r5000pc 150 r5000sc 150 180"));
    CHECK_STR(offered(teal), std::string("r4400sc 150 175 200 r4400sc-2mb 200 250 r4000sc 100 r4600sc 133"));
    CHECK_STR(offered(impact), std::string("r4400sc 175 r4400sc-2mb 200 250"));
    CHECK_STR(offered(r10k), std::string("r10000 175 195"));
    // The graphics: Newport and XZ in the Indy and the teal Indigo2, the IMPACT
    // boards in the other two, whose menus offer nothing else.
    for (const app::Platform* p : {&indy, &teal}) {
        CHECK(p->takes("xl24"));
        CHECK(p->takes("xz"));
        CHECK(!p->takes("max-impact"));
        CHECK(p->headless);
    }
    CHECK_EQ(indy.graphics.size(), 3u);
    CHECK(indy.takes("xl8"));
    CHECK_EQ(teal.graphics.size(), 4u);
    CHECK(teal.takes("elan"));
    CHECK(teal.takes("extreme"));
    for (const app::Platform* p : {&impact, &r10k}) {
        CHECK_EQ(p->graphics.size(), 6u);
        for (const char* g : {"solid-impact", "high-impact-1mb", "high-impact", "high-impact-aa", "max-impact-1mb", "max-impact"}) CHECK(p->takes(g));
        CHECK(!p->takes("xl24"));
        CHECK(!p->headless);
    }
    for (const app::Platform& p : app::platforms()) {
        CHECK(p.graphics.empty() ? p.headless : p.takes(p.usual_graphics));
        for (const char* g : p.graphics) CHECK(app::find_graphics_model(g) != nullptr);
    }
    const app::Platform& indigo = *app::find_platform("indigo");
    CHECK_STR(offered(indigo), std::string("r3000 33"));
    CHECK(indigo.takes("elan") && indigo.takes("lg1") && !indigo.takes("extreme"));
    CHECK((indigo.ram_sizes() == std::vector<unsigned>{8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 96}));
    const app::Platform& onyx = *app::find_platform("onyx");
    CHECK_STR(offered(onyx), std::string("r4400sc 150 r10000 195"));
    CHECK_EQ(onyx.graphics.size(), 2u);
    CHECK(onyx.takes("re2") && onyx.takes("re2-rm5"));
    CHECK((onyx.ram_sizes() == std::vector<unsigned>{128, 256, 512, 1024}));
    for (const app::Platform& p : app::platforms()) CHECK(app::find_cpu_model(p.cpu)->fits(p));
    CHECK_EQ(indy.ram_sizes().back(), 256u);
    CHECK_EQ(teal.ram_sizes().back(), 384u);
    CHECK_EQ(r10k.ram_sizes().front(), 64u);
    CHECK_EQ(r10k.ram_sizes().back(), 1024u);
    {
        app::Settings r;
        r.machine = "indigo2-r10000";
        app::make_consistent(r, false);
        CHECK_STR(r.cpu, std::string("r10000"));
        CHECK_EQ(r.cpu_mhz, 175.0);
        CHECK_STR(r.graphics_board, std::string("max-impact"));  // no Newport driver there
        std::string error;
        CHECK(app::check_hardware(r, false, error));
        r.graphics_board = "xl24";
        CHECK(!app::check_hardware(r, false, error));
    }

    // From any machine to any other, whatever was chosen: what comes out is
    // one SGI sold.
    for (const app::Platform& from : app::platforms())
        for (const app::Platform& to : app::platforms())
            for (const auto& m : app::cpu_models())
                for (double mhz : m.mhz(from))
                    for (bool graphics : {false, true}) {
                        app::Settings t;
                        t.machine = from.id, t.cpu = m.id, t.cpu_mhz = mhz, t.graphics = graphics;
                        const std::string board = from.graphics.empty() ? "" : from.graphics.front();
                        t.graphics_board = board;
                        t.machine = to.id;
                        app::make_consistent(t, true);
                        CHECK_EQ(t.graphics, !to.graphics.empty());  // the windows offer no machine without
                        CHECK(!to.takes(board) || t.graphics_board == board);
                        std::string error;
                        CHECK(app::check_hardware(t, false, error));
                    }

    // Indy R5000SC at 180 MHz with 256 MiB moved to the Indigo2: an R4400SC
    // at its first clock; the memory fits as it is.
    app::Settings s;
    s.cpu = "r5000sc", s.cpu_mhz = 180, s.ram_mb = 256;
    s.machine = "indigo2";
    app::make_consistent(s, false);
    CHECK_STR(s.cpu, std::string("r4400sc"));
    CHECK_EQ(s.cpu_mhz, 150.0);
    CHECK_EQ(s.ram_mb, 256u);
    // Back to the Indy with 384 MiB: the largest size that fits there.
    s.ram_mb = 384, s.cpu_mhz = 250;
    s.machine = "indy";
    app::make_consistent(s, false);
    CHECK_EQ(s.ram_mb, 256u);
    CHECK_EQ(s.cpu_mhz, 250.0);  // kept: the processor did not change
    bool noted = false;
    for (const auto& n : app::configuration_notes(s)) noted |= n.find("250 MHz") != std::string::npos;
    CHECK(noted);
    // A new processor takes a clock it shipped at.
    s.cpu = "r4600sc";
    app::make_consistent(s, true);
    CHECK_EQ(s.cpu_mhz, 133.0);
}

TEST(settings_check_hardware_refuses_impossible_combinations) {
    std::string error;
    app::Settings s;
    CHECK(app::check_hardware(s, false, error));  // the defaults
    s.machine = "indigo2", s.cpu = "r5000sc";
    CHECK(!app::check_hardware(s, false, error));
    CHECK(error.find("r4400sc, r4400sc-2mb, r4000sc, r4600sc") != std::string::npos);
    s.cpu = "r4400sc-2mb", s.cpu_mhz = 250, s.ram_mb = 384;
    CHECK(app::check_hardware(s, false, error));
    s.machine = "indy", s.cpu = "r4400sc";
    CHECK(!app::check_hardware(s, false, error));  // 250 MHz: not an Indy clock
    CHECK(error.find("150 MHz, 175 MHz, 200 MHz") != std::string::npos);
    CHECK(!app::check_hardware(s, true, error));  // and 384 MiB does not fit
    CHECK(error.find("384 MiB") != std::string::npos);
    s.ram_mb = 256;
    CHECK(app::check_hardware(s, true, error));
    // Graphics: no IMPACT in the Indy or the teal Indigo2, always in the others.
    s = {};
    for (const char* machine : {"indy", "indigo2"}) {
        s.machine = machine, s.graphics_board = "max-impact";
        CHECK(!app::check_hardware(s, false, error));
        CHECK(error.find("indigo2-impact") != std::string::npos);
        s.graphics = false;
        CHECK(app::check_hardware(s, false, error));
        s.graphics = true;
    }
    s.machine = "indigo2-impact", s.cpu = "r4400sc-2mb", s.cpu_mhz = 200;
    CHECK(app::check_hardware(s, false, error));
    s.graphics_board = "xl24";
    CHECK(!app::check_hardware(s, false, error));
    s.graphics = false;
    CHECK(!app::check_hardware(s, false, error));
    CHECK(error.find("always had an IMPACT") != std::string::npos);
}

TEST(settings_onyx_describes_its_own_machine) {
    std::string error;
    app::Settings s;
    s.machine = "onyx";
    app::make_consistent(s, true);
    CHECK(app::check_hardware(s, false, error));
    CHECK_EQ(s.ram_mb, 128u);
    CHECK_STR(s.graphics_board, std::string("re2"));
    s.disk = "/x/disk", s.cdroms = {"/x/cd"}, s.console = "graphics";
    const auto config = s.onyx_config();
    CHECK(config.graphics);
    CHECK_EQ(config.drives.size(), 1u);
    CHECK_EQ(config.drives[0].id, 1u);
    CHECK_EQ(config.cdroms.size(), 1u);
    CHECK_EQ(config.console, 'g');
    CHECK_EQ(config.ram_mb, 128u);
    s.ram_mb = 256;
    CHECK(app::check_hardware(s, false, error));
    CHECK_EQ(s.onyx_config().ram_mb, 256u);
    s.ram_mb = 64;
    CHECK(!app::check_hardware(s, false, error));
    CHECK(error.find("it takes 128") != std::string::npos);
    s.ram_mb = 128, s.graphics_board = "xl24";
    CHECK(!app::check_hardware(s, false, error));
    // Without its ROMs: what is missing.
    s.graphics_board = "re2", s.prom_dir = temp_path("vb_no_such_folder");
    app::PromImage p;
    CHECK(!app::select_prom(s, p, error));
    CHECK(error.find("ROM folder") != std::string::npos);
    s.prom_dir.clear();  // the built-in one needs none
    CHECK(app::select_prom(s, p, error) && p.path.empty() && p.system == "ip19");
    // From the command line, all it needs is its name.
    app::Options o;
    CHECK(app::parse_options({"--machine", "onyx"}, o, error));
    CHECK_EQ(o.settings.ram_mb, 128u);
    CHECK_STR(o.settings.graphics_board, std::string("re2"));
    CHECK(o.settings.onyx_config().graphics_gpu);
    const std::string path = temp_path("vb_settings_onyx_test.ini");
    app::Settings loaded;
    // One processor, or several.
    CHECK_EQ(o.settings.onyx_config().processors, 1u);
    CHECK(app::parse_options({"--machine", "onyx", "--cpu", "4x"}, o, error));
    CHECK_EQ(o.settings.onyx_config().processors, 4u);
    CHECK_STR(o.settings.cpu, std::string("r4400sc"));
    CHECK(app::save_settings(path, o.settings, error) && app::load_settings(path, loaded, error));
    CHECK_EQ(loaded.processors, 4u);
    CHECK(app::parse_options({"--settings", path, "--machine", "indy"}, o, error));  // another machine has what it can
    CHECK_EQ(o.settings.processors, 1u);
    CHECK(app::parse_options({"--machine", "onyx", "--cpu", "2xr4400sc@150"}, o, error));
    CHECK_EQ(o.settings.processors, 2u);
    CHECK(!app::parse_options({"--machine", "onyx", "--cpu", "3x"}, o, error));
    CHECK(!app::parse_options({"--machine", "indy", "--cpu", "2x"}, o, error));
    CHECK(!app::parse_options({"--machine", "onyx", "--graphics", "re2,cpu"}, o, error));
    std::remove(path.c_str());
}

TEST(proms_are_identified_and_chosen_for_the_machine) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_path("vb_proms_test");
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto image = [&](const char* name, const std::string& version) {
        std::string data(4096, '\0');
        data.replace(1000, version.size(), version);
        std::ofstream(dir / name, std::ios::binary) << data;
    };
    image("a.bin", "SGI Version 5.0 Rev B6 IP24 Sep 28, 1994");
    image("b.bin", "SGI Version 5.3 Rev B10 R4X00/R5000 IP24 Feb 12, 1996");
    image("c.bin", "SGI Version 5.1 Rev B IP22 Sep 16, 1993");
    image("notes.txt", "nothing to see");
    CHECK_EQ(app::scan_proms(dir.string()).size(), 3u);
    const app::PromImage b = app::identify_prom((dir / "b.bin").string());
    CHECK_STR(b.system, std::string("ip24"));
    CHECK_STR(b.version, std::string("5.3 Rev B10"));
    CHECK(b.r5000);

    app::Settings s;
    s.prom_dir = dir.string();
    app::PromImage p;
    std::string error;
    CHECK(app::select_prom(s, p, error));  // Indy: the newest
    CHECK_STR(fs::path(p.path).filename().string(), std::string("b.bin"));
    s.machine = "indigo2";
    CHECK(app::select_prom(s, p, error));
    CHECK_STR(fs::path(p.path).filename().string(), std::string("c.bin"));
    // The Indigo2 IMPACT and an R4600 need a PROM newer than that one.
    s.machine = "indigo2-impact", s.graphics_board = "max-impact";
    CHECK(!app::select_prom(s, p, error));
    CHECK(error.find("predates IMPACT") != std::string::npos);
    s.machine = "indigo2", s.graphics_board = "xl24", s.cpu = "r4600sc";
    CHECK(!app::select_prom(s, p, error));
    CHECK(error.find("070-1367-012") != std::string::npos);
    s.cpu = "r4400sc";
    // An Indy with an R5000 and only the 5.0 PROM: refused, saying why.
    fs::remove(dir / "b.bin");
    s.machine = "indy", s.cpu = "r5000sc";
    CHECK(!app::select_prom(s, p, error));
    CHECK(error.find("predates the R5000") != std::string::npos);
    s.cpu = "r4600sc";
    CHECK(app::select_prom(s, p, error));
    // ... which needs a graphics board.
    s.graphics = false;
    CHECK(!app::select_prom(s, p, error));
    CHECK(error.find("without a graphics board") != std::string::npos);
    s.graphics = true;
    // No PROM at all for the Indigo2.
    fs::remove(dir / "c.bin");
    s.machine = "indigo2", s.cpu = "r4400sc";
    CHECK(!app::select_prom(s, p, error));
    CHECK(error.find("no Indigo2 (IP22) boot PROM") != std::string::npos);
    // A dump read with its bytes swapped is recognised and put right.
    {
        std::string data(4096, '\0');
        const std::string version = "SGI Version 5.1 Rev B IP22 Sep 16, 1993";
        data.replace(1000, version.size(), version);
        data[0] = 0x0B, data[1] = 0xF0;
        for (std::size_t i = 0; i < data.size(); i += 2) std::swap(data[i], data[i + 1]);
        std::ofstream(dir / "swapped.bin", std::ios::binary) << data;
    }
    CHECK(app::select_prom(s, p, error));
    CHECK(p.byte_swapped);
    CHECK_STR(p.version, std::string("5.1 Rev B"));
    std::vector<u8> contents;
    CHECK(app::read_prom(p, contents, error));
    CHECK_EQ(contents[0], 0x0Bu);
    CHECK_EQ(contents[1], 0xF0u);
    fs::remove_all(dir);
}

TEST(blank_images_are_created_once) {
    const std::string path = temp_path("vb_blank_test.img");
    std::filesystem::remove(path);
    std::string error;
    CHECK(app::create_blank_image(path, 1u << 20, error));
    CHECK_EQ(std::filesystem::file_size(path), u64{1} << 20);
    CHECK(!app::create_blank_image(path, 4096, error));  // never replaces a file
    CHECK_EQ(std::filesystem::file_size(path), u64{1} << 20);
    std::filesystem::remove(path);
}

TEST(cdrom_lock_holds_the_disc_in) {
    const std::string path = temp_path("vb_cd_lock_test.img");
    {
        std::ofstream f(path, std::ios::binary);
        f << std::string(4096, 'x');
    }
    {
        ScsiDisk cd(ScsiDisk::Kind::CdRom, path);
        const u8 prevent[6] = {0x1E, 0, 0, 0, 1, 0};
        CHECK_EQ(cd.command(prevent, 6).status, 0x00);
        CHECK(cd.removal_prevented());
        const u8 eject[6] = {0x1B, 0, 0, 0, 0x02, 0};
        CHECK_EQ(cd.command(eject, 6).status, 0x02);  // check condition: removal prevented
        CHECK(cd.loaded());
        const u8 allow[6] = {0x1E, 0, 0, 0, 0, 0};
        cd.command(allow, 6);
        cd.eject();  // the drive's button
        CHECK(!cd.loaded());
        const u8 tur[6] = {0x00};
        CHECK_EQ(cd.command(tur, 6).status, 0x02);
    }
    std::filesystem::remove(path);
}

TEST(options_describe_a_machine) {
    std::string error;
    const auto parse = [&](std::vector<std::string> args, app::Options& o) {
        o = {};
        error.clear();
        return app::parse_options(args, o, error);
    };
    app::Options o;
    CHECK(parse({}, o));
    CHECK(!o.machine_given);
    CHECK(parse({"--log", "info"}, o));  // the messages only: nothing to power on
    CHECK(!o.machine_given && o.foreground);
    CHECK(parse({"--machine", "indigo2-impact", "--cpu", "r4400sc-2mb@250", "--graphics", "high-impact", "--roms", "some/roms"}, o));
    CHECK(o.machine_given && !o.headless);
    CHECK_STR(o.settings.cpu, std::string("r4400sc-2mb"));
    CHECK_EQ(o.settings.cpu_mhz, 250.0);
    CHECK_STR(o.settings.graphics_board, std::string("high-impact"));
    CHECK_STR(o.settings.prom_dir, std::string("some/roms"));
    // What is left out comes from the machine.
    CHECK(parse({"--machine", "indigo", "--ram", "24", "--roms", "some/roms"}, o));
    CHECK_STR(o.settings.cpu, std::string("r3000"));
    CHECK_EQ(o.settings.cpu_mhz, 33.0);
    CHECK(o.settings.graphics);
    CHECK_STR(o.settings.graphics_board, std::string("elan"));
    CHECK_EQ(o.settings.indigo_config().ram_mb, 24u);
    CHECK_EQ(o.settings.indigo_config().console, 'g');
    CHECK(!parse({"--machine", "indigo", "--ram", "128"}, o));
    CHECK(!parse({"--machine", "indigo", "--graphics", "extreme"}, o));
    CHECK(parse({"--machine", "indigo2-r10000", "--ram", "128"}, o));
    CHECK_STR(o.settings.cpu, std::string("r10000"));
    CHECK_STR(o.settings.graphics_board, std::string("max-impact"));
    CHECK(parse({"--graphics", "none", "--forward", "2323:23", "--forward", "udp:69:69", "--share", "/a,b,ro", "--audio", "record"}, o));
    CHECK(!o.settings.graphics && o.settings.audio && o.settings.audio_in && o.settings.share_read_only);
    CHECK_STR(o.settings.share, std::string("/a,b"));
    CHECK_EQ(o.settings.forwards.size(), 2u);
    CHECK(!o.settings.forwards[0].udp && o.settings.forwards[1].udp);
    CHECK(parse({"--debug", "no-jit,max=1000", "--debug", "graphics-rev=3"}, o));
    CHECK(!o.settings.jit && o.headless && o.max_cycles == 1000 && o.settings.graphics_rev == 3);
    CHECK(o.settings.timing == Pacer::Mode::Free);
    CHECK(parse({"--debug", "max=1000", "--timing", "cycle"}, o));
    CHECK(o.settings.timing == Pacer::Mode::Cycle);

    CHECK(!parse({"--cpu", "r4400sc@177"}, o));
    CHECK(error.find("any-clock") != std::string::npos);
    CHECK(parse({"--cpu", "r4400sc@177", "--debug", "any-clock"}, o));
    CHECK_EQ(o.settings.cpu_mhz, 177.0);
    CHECK(!parse({"--colour", "blue"}, o));
    CHECK(!parse({"--ram"}, o));
    CHECK(!parse({"--audio", "loud"}, o));
    CHECK(!parse({"--debug", "no-jit,nonsense"}, o));

    CHECK(parse({"--help"}, o));
    CHECK(o.print.find("--roms") != std::string::npos);
    CHECK(parse({"--help", "indigo2-r10000"}, o));
    CHECK(o.print.find("r10000") != std::string::npos && o.print.find("r5000") == std::string::npos);
    CHECK(!parse({"--help", "onion"}, o));

    // Options override the settings file, wherever it is named.
    const std::string path = temp_path("vb_options_test.ini");
    app::Settings s;
    s.ram_mb = 128, s.disk = "a.img";
    CHECK(app::save_settings(path, s, error));
    CHECK(parse({"--ram", "96", "--settings", path}, o));
    CHECK_EQ(o.settings.ram_mb, 96u);
    CHECK_STR(o.settings.disk, std::string("a.img"));
    std::filesystem::remove(path);
}

#if !defined(_WIN32)
TEST(app_user_folders) {
    const auto set = [](const char* name, const char* value) { value ? setenv(name, value, 1) : unsetenv(name); };
    std::array<std::pair<const char*, std::optional<std::string>>, 3> before{{{"HOME", {}}, {"XDG_CONFIG_HOME", {}}, {"XDG_DATA_HOME", {}}}};
    for (auto& [name, value] : before) if (const char* v = std::getenv(name)) value = v;
    const std::string home = temp_path("vb_home_test");
    std::filesystem::create_directory(home);
    set("HOME", home.c_str()), set("XDG_CONFIG_HOME", nullptr), set("XDG_DATA_HOME", nullptr);
    CHECK_STR(app::user_machines_folder(), home + "/.config/violetbox/machines/");
    CHECK_STR(app::user_log_file(), home + "/.local/share/violetbox/violetbox.log");
    CHECK(std::filesystem::is_directory(home + "/.config/violetbox/machines"));
    CHECK(std::filesystem::is_directory(home + "/.local/share/violetbox/diskImages"));
    set("XDG_DATA_HOME", (home + "/data").c_str());
    CHECK_STR(app::user_data_folder(), home + "/data/violetbox");
    for (const auto& [name, value] : before) set(name, value ? value->c_str() : nullptr);
    std::filesystem::remove_all(home);
}
#endif

TEST(machines_are_kept_copied_and_renamed) {
    namespace fs = std::filesystem;
    const auto set = [](const char* name, const char* value) { value ? setenv(name, value, 1) : unsetenv(name); };
    std::array<std::pair<const char*, std::optional<std::string>>, 2> before{{{"XDG_CONFIG_HOME", {}}, {"XDG_DATA_HOME", {}}}};
    for (auto& [name, value] : before) if (const char* v = std::getenv(name)) value = v;
    const std::string home = temp_path("vb_machines_test");
    fs::remove_all(home);
    fs::create_directory(home);
    set("XDG_CONFIG_HOME", (home + "/config").c_str()), set("XDG_DATA_HOME", (home + "/data").c_str());
    const auto go_on = [](double) { return true; };
    const auto files_in = [&](const char* folder) {
        const fs::directory_iterator all(home + "/data/violetbox/" + folder);
        return std::distance(begin(all), end(all));
    };
    std::string error;
    app::Settings s, loaded;

    CHECK(app::machine_names().empty());
    s.machine = "onyx", s.ram_mb = 256, s.cdroms = {"a.iso"};
    CHECK(app::create_machine("Onyx", s, 64u << 20, error));
    CHECK(app::load_settings(app::machine_file("Onyx"), loaded, error));
    CHECK_STR(loaded.machine, std::string("onyx"));
    CHECK_EQ(loaded.ram_mb, 256u);
    CHECK_EQ(loaded.cdroms.size(), 1u);
    CHECK_EQ(fs::file_size(loaded.disk), u64{64} << 20);
    std::vector<u8> settings;
    CHECK(app::read_nvram(loaded.nvram, app::platform_of(loaded), settings, error) && settings.empty());  // new
    CHECK(!app::create_machine("Onyx", s, 1u << 20, error));  // never replaces one, and cleans up
    CHECK_EQ(files_in("diskImages"), 1);
    CHECK_EQ(files_in("nvram"), 1);
    for (const char* bad : {"", ".x", "a/b", "a\nb"}) CHECK(!app::add_machine(bad, s, error));
    CHECK_STR(app::free_machine_name("Onyx"), std::string("Onyx 2"));

    // A copy has the same contents, holes included, in files of its own.
    const std::string disk = loaded.disk, nvram = loaded.nvram;
    {
        std::fstream f(disk, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(40 << 20);
        f << "IRIX";
        std::ofstream(nvram, std::ios::binary) << "settings";
    }
    CHECK(app::copy_machine("Onyx", "Onyx copy", true, go_on, error));
    CHECK(app::load_settings(app::machine_file("Onyx copy"), loaded, error));
    CHECK(loaded.disk != disk && loaded.nvram != nvram);
    CHECK_EQ(loaded.ram_mb, 256u);
    CHECK_EQ(fs::file_size(loaded.disk), u64{64} << 20);
    CHECK(app::space_used(loaded.disk) < (32u << 20));
    {
        std::ifstream f(loaded.disk, std::ios::binary);
        f.seekg(40 << 20);
        std::string text(4, ' ');
        f.read(text.data(), 4);
        CHECK_STR(text, std::string("IRIX"));
        std::ifstream n(loaded.nvram);
        std::getline(n, text);
        CHECK_STR(text, std::string("settings"));
    }
    CHECK(app::copy_machine("Onyx", "Bare", false, go_on, error));
    CHECK(app::load_settings(app::machine_file("Bare"), loaded, error) && loaded.disk.empty() && !loaded.nvram.empty());
    // Stopped, or onto one that exists: nothing is left behind.
    error.clear();
    CHECK(!app::copy_machine("Onyx", "Stopped", true, [](double) { return false; }, error));
    CHECK(error.empty() && !app::machine_exists("Stopped"));
    CHECK(!app::copy_machine("Onyx", "Bare", true, go_on, error));
    CHECK_EQ(files_in("diskImages"), 2);
    CHECK_EQ(files_in("nvram"), 3);

    // Disks and NVRAMs belong to one machine.
    s.disk = disk;
    CHECK(!app::check_files_unshared(s, {}, error));
    CHECK(app::check_files_unshared(s, app::machine_file("Onyx"), error));
    CHECK_EQ(app::own_files("Onyx").size(), 2u);
    CHECK(app::add_machine("Twin", s, error));
    CHECK_EQ(app::own_files("Onyx").size(), 1u);
    CHECK_EQ(app::own_files("Twin").size(), 0u);

    CHECK(!app::rename_machine("Onyx", "Bare", error));
    CHECK(app::rename_machine("Onyx", "Big one", error));
    CHECK(!app::machine_exists("Onyx") && app::machine_exists("Big one"));
    CHECK_EQ(app::machine_names().size(), 4u);
    // The command line takes a name of the list, and options override its settings.
    app::Options o;
    CHECK(app::parse_options({"--settings", "Big one", "--ram", "512"}, o, error));
    CHECK_STR(o.settings_file, app::machine_file("Big one"));
    CHECK_EQ(o.settings.ram_mb, 512u);
    CHECK_STR(o.settings.disk, disk);

    for (const auto& [name, value] : before) set(name, value ? value->c_str() : nullptr);
    fs::remove_all(home);
}

// The Indy's settings are in its clock chip from byte 64 on, the Indigo2's before the clock chip's contents. An Onyx's are nothing like it.
TEST(nvram_file_knows_its_machine) {
    const std::string path = temp_path("vb_nvram_format");
    const app::Platform &indy = *app::find_platform("indy"), &indigo2 = *app::find_platform("indigo2"), &onyx = *app::find_platform("onyx");
    std::vector<u8> small(8192), big(256 + 8192), other(4096), got;
    for (std::size_t i = 0; i < 8192; ++i) small[i] = big[256 + i] = static_cast<u8>(i * 7 + (i >> 8));
    for (std::size_t i = 0; i < 256; ++i) big[i] = small[64 + i];
    for (std::size_t i = 0; i < 4096; ++i) other[i] = static_cast<u8>(i * 5);
    std::string error;
    app::write_nvram(path, indy, small);
    CHECK(app::read_nvram(path, indy, got, error) && got == small);
    CHECK(app::read_nvram(path, indigo2, got, error) && got == big);
    CHECK(!app::read_nvram(path, onyx, got, error) && got.empty());
    app::write_nvram(path, indigo2, big);
    CHECK(app::read_nvram(path, indigo2, got, error) && got == big);
    CHECK(app::read_nvram(path, *app::find_platform("indigo2-r10000"), got, error) && got == big);
    CHECK(app::read_nvram(path, indy, got, error) && got == small);
    app::write_nvram(path, onyx, other);
    CHECK(app::read_nvram(path, onyx, got, error) && got == other);
    CHECK(!app::read_nvram(path, indy, got, error));
    // The Indigo's settings are its own.
    const app::Platform& indigo = *app::find_platform("indigo");
    CHECK(!app::read_nvram(path, indigo, got, error));
    const std::vector<u8> settings(small.begin(), small.begin() + 256);
    app::write_nvram(path, indigo, settings);
    CHECK(app::read_nvram(path, indigo, got, error) && got == settings);
    CHECK(!app::read_nvram(path, indigo2, got, error));
    // One wrong character, or an end that is missing.
    app::write_nvram(path, indy, small);
    std::string text;
    std::getline(std::ifstream(path, std::ios::binary), text, '\0');
    for (std::string bad : {text, text.substr(0, 4096), text.substr(0, 8192)}) {
        if (bad.size() == text.size()) bad[1000] = bad[1000] == 'A' ? 'B' : 'A';
        std::ofstream(path, std::ios::binary) << bad;
        error.clear();
        CHECK(!app::read_nvram(path, indy, got, error) && !error.empty() && got.empty());
    }
    std::ofstream(path, std::ios::binary) << std::string(8192, '\0');  // some other file
    CHECK(!app::read_nvram(path, indy, got, error));
    std::filesystem::remove(path);
}

TEST(session_keeps_the_nvram_file_it_was_powered_on_with) {
    const std::string first = temp_path("vb_nvram_first"), second = temp_path("vb_nvram_second");
    const auto contents = [](const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    std::ofstream(second, std::ios::binary) << "second";
    app::Settings s;
    s.nvram = first;
    std::string error;
    std::filesystem::remove(first);
    CHECK(app::create_nvram(first, app::platform_of(s), error));
    app::Session session(s);
    CHECK(session.power_on(error));
    s.nvram = second;
    session.set_settings(s);
    session.power_off();
    CHECK_STR(contents(second), std::string("second"));
    std::vector<u8> image;
    CHECK(app::read_nvram(first, app::platform_of(s), image, error));
    CHECK_EQ(image.size(), 8192u);
    std::filesystem::remove(first);
    std::filesystem::remove(second);
}

TEST(session_keeps_its_disk_and_nvram_to_itself) {
    const std::string disk = temp_path("vb_lock_disk"), nvram = temp_path("vb_lock_nvram"), link = temp_path("vb_lock_link");
    for (const std::string& path : {disk, nvram, link}) std::filesystem::remove(path);
    std::string error;
    CHECK(app::create_blank_image(disk, 1u << 20, error));
    CHECK(app::create_nvram(nvram, app::platform_of({}), error));
    std::filesystem::create_symlink(disk, link);
    app::Settings s, same_disk, same_nvram;
    s.disk = disk, s.nvram = nvram;
    same_disk.disk = link;
    same_nvram.nvram = nvram;
    app::Session session(s), second(s), third(same_disk), fourth(same_nvram);
    for (int round = 0; round < 2; ++round) {  // the second time with the NVRAM replaced by its save
        error.clear();
        CHECK(session.power_on(error));
        for (app::Session* other : {&second, &third, &fourth}) {
            error.clear();
            CHECK(!other->power_on(error));
            CHECK(!error.empty() && !other->on());
        }
        session.power_off();
    }
    error.clear();
    CHECK(second.power_on(error));  // free again
    second.power_off();
    for (const std::string& path : {disk, nvram, link}) std::filesystem::remove(path);
}
