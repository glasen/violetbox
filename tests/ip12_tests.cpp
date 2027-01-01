// SPDX-License-Identifier: GPL-2.0-or-later
// The R3000 Indigo's chips, used through the machine's bus as SGI's PROM does.
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/endian.h"
#include "devices/dp8572.h"
#include "machine/ip12/indigo.h"
#include "mips_asm.h"
#include "net/net_backend.h"
#include "test.h"

using namespace vb;
using namespace vb::test::as;
using ip12::Hpc1;
using ip12::Indigo;
using ip12::Int2;
using ip12::Pic1;

namespace {

constexpr u32 kSelf = 0x1000FFFF;  // b . (its delay slot is a nop)

struct Rig {
    std::unique_ptr<Indigo> machine;
    explicit Rig(unsigned ram_mb = 64, std::vector<u32> prom = {kSelf, 0}, std::string disk = {}, bool graphics = false) {
        ip12::Config config;
        config.ram_mb = ram_mb;
        config.disk_image = std::move(disk);
        config.graphics = graphics ? ip12::Config::Graphics::Elan : ip12::Config::Graphics::None;
        machine = std::make_unique<Indigo>(config);
        std::vector<u8> image(prom.size() * 4);
        for (std::size_t i = 0; i < prom.size(); ++i) store_be<u32>(&image[i * 4], prom[i]);
        machine->load_prom_image(image.data(), image.size());
    }
    template <typename T = u32> T read(u32 address) {
        T value{};
        CHECK(machine->bus().read<T>(address, value));
        return value;
    }
    template <typename T = u32> void write(u32 address, T value) { machine->bus().write<T>(address, value); }
    u8 int2(unsigned reg) { return read<u8>(Hpc1::kBase + Hpc1::kInt2 + 4 * reg + 3); }
    void int2(unsigned reg, u8 value) { write<u8>(Hpc1::kBase + Hpc1::kInt2 + 4 * reg + 3, value); }
    bool line(unsigned n) { return machine->cpu().cp0_read(mips::R3000::kCause) & 1u << (10 + n); }
};

}  // namespace

TEST(dp8572_keeps_and_sets_the_time) {
    using C = Dp8572;
    double host = 1e9 + 0.25;  // 2001-09-09 01:46:40, a Sunday
    C clock(1970);
    clock.set_time_source([&] { return host; });
    const auto mode = [&](bool select) { clock.write(C::kMainStatus, select ? C::kRegisterSelect : 0); };
    mode(true);
    CHECK_EQ(clock.read(C::kRealTimeMode), C::kClockStart | C::kPowerFail);
    mode(false);
    CHECK_EQ(clock.read(C::kHundredths), 0x25);
    CHECK_EQ(clock.read(C::kSeconds), 0x40);
    CHECK_EQ(clock.read(C::kYear), 0x31);
    CHECK_EQ(clock.read(C::kWeekday), 1);
    CHECK_EQ(clock.read(C::kDayOfYear), 0x52);
    CHECK_EQ(clock.read(C::kDayOfYearHundreds), 2);
    // The time save registers stand still, whatever the time does.
    clock.write(C::kTimeSaveControl, C::kTimeSave);
    clock.write(C::kTimeSaveControl, 0);
    host += 3600;
    CHECK_EQ(clock.read(C::kSavedSeconds), 0x40);
    CHECK_EQ(clock.read(C::kSavedHours), 0x01);
    CHECK_EQ(clock.read(C::kSavedMonth), 0x09);
    CHECK_EQ(clock.read(C::kHours), 0x02);
    // Stop it, set it to 1992-07-09 12:34:56, start it.
    mode(true);
    clock.write(C::kRealTimeMode, 0);
    const u8 set[] = {0, 0x56, 0x34, 0x12, 0x09, 0x07, 0x22};
    for (unsigned i = 0; i < 7; ++i) clock.write(C::kHundredths + i, set[i]);
    host += 1000;
    CHECK_EQ(clock.read(C::kSeconds), 0x56);
    clock.write(C::kRealTimeMode, C::kClockStart | C::kPowerFail);
    host += 4;
    CHECK_EQ(clock.read(C::kSeconds), 0x00);
    CHECK_EQ(clock.read(C::kMinutes), 0x35);
    CHECK_EQ(clock.read(C::kDay), 0x09);
    CHECK_EQ(clock.read(C::kYear), 0x22);
    // The weekday is what it was set to; the saved time follows until the bit is cleared.
    clock.write(C::kWeekday, 7);
    mode(false);
    clock.write(C::kTimeSaveControl, C::kTimeSave);
    host += 86400;
    CHECK_EQ(clock.read(C::kWeekday), 1);
    clock.write(C::kTimeSaveControl, 0);
    host += 86400;
    CHECK_EQ(clock.read(C::kSavedDay), 0x10);
    // Plain memory, and the second page apart from the first.
    clock.write(0x15, 0xA5);
    clock.write(C::kMainStatus, C::kPageSelect);
    clock.write(0x15, 0x5A);
    CHECK_EQ(clock.read(0x15), 0x5A);
    mode(false);
    CHECK_EQ(clock.read(0x15), 0xA5);
}

TEST(ip12_memory_banks_show_their_size) {
    CHECK((ip12::ram_banks(24) == std::array<unsigned, 3>{16, 8, 0}));
    CHECK((ip12::ram_banks(96) == std::array<unsigned, 3>{32, 32, 32}));
    CHECK_EQ(ip12::ram_banks(88)[0], 0u);
    Rig r(24);
    (void)r.read(0);
    CHECK(r.line(5));  // no memory until it is set up
    r.write<u32>(Pic1::kBase + Pic1::kErrorClear, 0);
    // As the PROM does it: 64 MiB for each bank, then see where a value shows again.
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig0, 0x0F000F10);
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig1, 0x0F200F30);
    const auto size = [&](u32 base) {
        r.write<u32>(base, 0x3366CC99);
        if (r.read(base) != 0x3366CC99) return 0u;
        for (unsigned mb = 4; mb <= 32; mb *= 2) {
            r.write<u32>(base + (mb << 20), 0xCC993366);
            if (r.read(base) == 0xCC993366) return mb;
        }
        return 64u;
    };
    CHECK_EQ(size(0), 16u);
    CHECK_EQ(size(0x04000000), 8u);
    CHECK_EQ(size(0x08000000), 0u);
    CHECK_EQ(size(0x0C000000), 0u);
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig0, 0x03000104);
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig1, 0x003F003F);
    for (u32 mb = 0; mb < 24; ++mb) r.write<u32>(mb << 20, mb);
    for (u32 mb = 0; mb < 24; ++mb) CHECK_EQ(r.read(mb << 20), mb);
    CHECK(!r.line(5));
    (void)r.read(24u << 20);
    CHECK(r.line(5));
}

TEST(ip12_memory_controller_reports_bus_errors) {
    Rig r;
    CHECK_EQ(r.read(Pic1::kBase + Pic1::kSysId) & 1, 0u);  // an FPU
    (void)r.read(0x1F400000);
    CHECK(r.line(5));
    r.write<u32>(Pic1::kBase + Pic1::kErrorClear, 0);
    CHECK(!r.line(5));
    r.write<u32>(0x1F400010, 1);
    r.write<u32>(0x1F600000, 1);
    CHECK(r.line(5));
    CHECK_EQ(r.read(Pic1::kBase + Pic1::kCpuErrorAddress), 0x1F400010u);
    r.write<u8>(Pic1::kBase + Pic1::kErrorClear, 0);
    CHECK(!r.line(5));
    // Parts of a word
    r.write<u32>(Pic1::kBase + Pic1::kDescriptorBase, 0xF);
    CHECK_EQ(r.read<u8>(Pic1::kBase + Pic1::kDescriptorBase), 0);
    CHECK_EQ(r.read<u8>(Pic1::kBase + Pic1::kDescriptorBase + 3), 0xF);
    r.write<u8>(Pic1::kBase + Pic1::kDescriptorBase + 1, 0x12);
    CHECK_EQ(r.read(Pic1::kBase + Pic1::kDescriptorBase), 0x0012000Fu);
    CHECK_EQ(r.read(0x1FBD0000), 0x8000u);
    CHECK_EQ(r.read(0x1FBE0000), 0u);
}

TEST(ip12_reset_bit_restarts_the_machine) {
    // Sets a register of the PIC1, then the reset bit.
    Rig r(64, {LUI(8, 0xBFA0), LUI(9, 0xBFAA), SW(8, 0, 9), ADDIU(10, 0, 0x202), SW(10, 0, 8), kSelf, 0});
    r.machine->run(5);
    CHECK_EQ(r.read(Pic1::kBase + Pic1::kDescriptorBase), 0xBFA00000u);
    const u64 before = r.machine->cpu().instructions();
    r.machine->run(2);  // the reset, and the first two instructions again
    CHECK_EQ(r.read(Pic1::kBase + Pic1::kDescriptorBase), 0u);
    CHECK(r.machine->cpu().instructions() > before);
}

TEST(ip12_interrupts_reach_their_lines) {
    Rig r;
    for (const unsigned mask : {Int2::kMask0, Int2::kMask1, Int2::kMapMask0, Int2::kMapMask1}) {
        r.int2(mask, 0xA5);
        CHECK_EQ(r.int2(mask), 0xA5);
        r.int2(mask, 0);
    }
    CHECK_EQ(r.int2(Int2::kStatus0), 0);
    CHECK_EQ(r.int2(Int2::kStatus1), 1u << Int2::kLightGraphics);  // no Express graphics
    Int2& chip = r.machine->int2();
    chip.set_local0(Int2::kParallel, true);
    CHECK(!r.line(1));
    r.int2(Int2::kMask0, 1u << Int2::kParallel);
    CHECK(r.line(1));
    chip.set_local0(Int2::kParallel, false);
    CHECK(!r.line(1));
    chip.set_local1(Int2::kDsp, true);
    r.int2(Int2::kMask1, 1u << Int2::kDsp);
    CHECK(r.line(2));
    // Counter 2 divides 1 MHz by 1000, counter 0 that by 10: every 10 ms.
    const auto count = [&](unsigned counter, unsigned n) {
        r.int2(Int2::kPit + 3, static_cast<u8>(counter << 6 | 0x34));
        r.int2(Int2::kPit + counter, static_cast<u8>(n));
        r.int2(Int2::kPit + counter, static_cast<u8>(n >> 8));
    };
    count(2, 1000);
    count(0, 10);
    CHECK(!r.line(3));
    r.machine->run(33'000 * 9);
    CHECK(!r.line(3));
    r.machine->run(33'000 * 2);
    CHECK(r.line(3));
    CHECK(!r.line(4));
    r.int2(Int2::kTimerClear, 1);
    CHECK(!r.line(3));
    r.machine->run(33'000 * 10);
    CHECK(r.line(3));
}

TEST(ip12_serial_port_talks) {
    Rig r;
    std::string out;
    r.machine->set_serial_output([&](unsigned channel, u8 byte) {
        if (channel == 1) out.push_back(static_cast<char>(byte));
    });
    constexpr u32 control = Hpc1::kBase + 0xD13, data = Hpc1::kBase + 0xD17;
    const auto set = [&](u8 reg, u8 value) {
        r.write<u8>(control, reg);
        r.write<u8>(control, value);
    };
    set(3, 0xC1);  // receive, 8 bits
    set(5, 0x68);  // transmit, 8 bits
    set(1, 0x10);  // interrupt for every character received
    set(9, 0x08);
    for (const char c : std::string("ok")) {
        CHECK(r.read<u8>(control) & 0x04);
        r.write<u8>(data, static_cast<u8>(c));
        r.machine->run(10'000);
    }
    CHECK(out == "ok");
    r.machine->serial_input(1, 'x');
    r.machine->run(10'000);
    CHECK_EQ(r.int2(Int2::kStatus0), 1u << Int2::kSerial);
    CHECK_EQ(r.read<u8>(data), 'x');
    CHECK_EQ(r.int2(Int2::kStatus0), 0);
}

TEST(ip12_disk_controller_answers) {
    Rig r;
    r.write<u8>(Hpc1::kBase + 0x122, 0x17);
    (void)r.read<u8>(Hpc1::kBase + 0x126);
    r.write<u8>(Hpc1::kBase + 0x122, 2);
    r.write<u8>(Hpc1::kBase + 0x126, 0xA5);
    r.write<u8>(Hpc1::kBase + 0x122, 2);
    CHECK_EQ(r.read<u8>(Hpc1::kBase + 0x126), 0xA5);
}

// A disk's first block by DMA, along a chain of two descriptors.
TEST(ip12_disk_dma_follows_its_chain) {
    const auto path = std::filesystem::temp_directory_path() / "vb_ip12_disk.img";
    std::vector<u8> block(1024);
    for (std::size_t i = 0; i < block.size(); ++i) block[i] = static_cast<u8>(i * 7);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size()));
    Rig r(64, {kSelf, 0}, path.string());
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig0, 0x07000000 | 0x0710);  // 32 MiB from 0
    constexpr u32 wd = Hpc1::kBase + 0x122, chain = 0x1000, first = 0x2FF0, second = 0x8001;
    const auto wd_write = [&](u8 reg, u8 value) { r.write<u8>(wd, reg), r.write<u8>(wd + 4, value); };
    r.write<u32>(chain, 100), r.write<u32>(chain + 4, first), r.write<u32>(chain + 8, chain + 0x20);
    r.write<u32>(chain + 0x20, 412), r.write<u32>(chain + 0x24, second | 1u << 31), r.write<u32>(chain + 0x28, 0);
    r.write<u8>(second + 412, 0xEE);

    const auto read_block = [&] {
        wd_write(0x01, 0x80);  // by DMA
        const u8 read6[] = {0x08, 0, 0, 0, 1, 0};
        for (u8 i = 0; i < 6; ++i) wd_write(static_cast<u8>(3 + i), read6[i]);
        wd_write(0x0F, 0), wd_write(0x10, 0);
        wd_write(0x12, 0), wd_write(0x13, 2), wd_write(0x14, 0);
        wd_write(0x15, 0x40 | 1);
        r.write<u32>(Hpc1::kBase + Hpc1::kScsiNext, chain);
        r.write<u32>(Hpc1::kBase + Hpc1::kScsiControl, 0x90);
        wd_write(0x18, 0x09);  // select and transfer
        r.machine->run(3'300'000);
        r.write<u8>(wd, 0x17);
        return r.read<u8>(wd + 4);
    };
    (void)read_block();  // the disk only says that it was switched on
    r.write<u32>(Hpc1::kBase + Hpc1::kScsiControl, 0);
    CHECK_EQ(read_block(), 0x16);
    CHECK_EQ(r.read<u32>(Hpc1::kBase + Hpc1::kScsiControl), 0x10u);  // done
    unsigned wrong = 0;
    for (u32 i = 0; i < 512; ++i) wrong += r.read<u8>(i < 100 ? first + i : second + i - 100) != block[i];
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(r.read<u8>(second + 412), 0xEE);
    std::filesystem::remove(path);
}

// A frame in two pieces goes out whole; one that comes in lands in the buffer
// handed over, with the Seeq's status behind it.
TEST(ip12_graphics_dma_and_retrace) {
    Rig r(64, {kSelf, 0}, {}, true);
    CHECK(!(r.int2(Int2::kStatus1) & 1u << Int2::kLightGraphics));
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig0, 0x07000000 | 0x0710);  // 32 MiB from 0
    constexpr u32 board = 0x1F000000, chain = 0x1000, picture = 0x3000;
    const auto descriptor = [&r](u32 at, u32 memory, u32 control, u32 gio, int stride, u32 lines, u32 next) {
        const u32 words[] = {memory, control, gio, static_cast<u32>(stride) << 16 | (lines - 1), next};
        for (u32 i = 0; i < 5; ++i) r.write<u32>(at + 4 * i, words[i]);
    };
    const auto start = [&r] {
        r.write<u32>(Pic1::kBase + Pic1::kDescriptorBase, chain);
        r.write<u32>(Pic1::kBase + Pic1::kDmaStart, 0);
        CHECK(r.read<u32>(Pic1::kBase + Pic1::kSysId) & 8);  // over already
    };
    // To the board: the last word of two lines, and then of a second descriptor.
    for (u32 i = 0; i < 16; ++i) r.write<u32>(picture + 4 * i, 0x100 + i);
    descriptor(chain, picture, 8, board, 8, 2, chain + 0x40);
    descriptor(chain + 0x40, picture + 0x20, 4 | 0x8000, board + 4, 0, 1, 0);
    start();
    CHECK_EQ(r.read<u32>(board), 0x105u);
    CHECK_EQ(r.read<u32>(board + 4), 0x108u);
    // To memory, the lines from the bottom up.
    descriptor(chain, picture + 0x10, 8 | 0x2000 | 0x8000, board, -16, 3, 0);
    start();
    const u32 expected[] = {0x105, 0x105, 0x105, 0x105, 0x105, 0x105, 0x106};
    for (u32 i = 0; i < 7; ++i) CHECK_EQ(r.read<u32>(picture + 4 * i), expected[i]);

    // The retrace is held until the configuration's bit clears it.
    r.int2(Int2::kConfig, 8);
    r.int2(Int2::kMask1, 1u << Int2::kRetrace);
    r.machine->run(33'000'000 / 55);
    CHECK(r.line(2));
    r.int2(Int2::kConfig, 0);
    CHECK(!r.line(2));
}

TEST(ip12_ethernet_sends_and_receives) {
    struct Wire final : net::NetBackend {
        std::vector<std::vector<u8>> sent;
        void send(const u8* frame, std::size_t length) override { sent.emplace_back(frame, frame + length); }
        void arrive(const std::vector<u8>& frame) { deliver(frame.data(), frame.size()); }
    } wire;
    Rig r;
    r.machine->set_network(&wire);
    r.write<u32>(Pic1::kBase + Pic1::kMemConfig0, 0x07000000 | 0x0710);
    using E = ip12::Ethernet;
    const auto reg = [&](u32 offset, u32 value) { r.write<u32>(Hpc1::kBase + offset, value); };
    const auto get = [&](u32 offset) { return r.read<u32>(Hpc1::kBase + offset); };
    const auto descriptor = [&](u32 at, u32 count, u32 buffer, u32 next) {
        r.write<u32>(at, count), r.write<u32>(at + 4, buffer), r.write<u32>(at + 8, next);
    };
    constexpr std::array<u8, 6> station = {8, 0, 0x69, 1, 2, 3};
    reg(E::kControl, 7), reg(E::kControl, 4);
    for (u32 i = 0; i < 6; ++i) reg(E::kSeeq + 4 * i, station[i]);
    reg(E::kSeeq + 0x18, 0xBE), reg(E::kSeeq + 0x1C, 0x0F);

    for (u32 i = 0; i < 100; ++i) r.write<u8>(i < 14 ? 0x3001 + i : 0x4FF8 + i, static_cast<u8>(i));
    descriptor(0x1000, 14, 0x3001, 0x1010);
    descriptor(0x1010, 86 | 1u << 31 | 1u << 15, 0x5006 | 1u << 31, 0x1020);
    reg(E::kTxNext, 0x1000), reg(E::kTxStatus, E::kTxActive);
    r.machine->run(330'000);
    CHECK_EQ(wire.sent.size(), 1u);
    CHECK_EQ(wire.sent.at(0).size(), 100u);
    for (u32 i = 0; i < 100; ++i) CHECK_EQ(wire.sent[0][i], i);
    CHECK_EQ(get(E::kTxStatus), 0x08u << 16);  // sent, and no longer active
    CHECK_EQ(get(E::kTxCurrent), 0x1010u);
    CHECK_EQ(get(E::kControl), 6u);
    CHECK(r.int2(Int2::kStatus0) & 1 << Int2::kEthernet);
    reg(E::kControl, 6);
    CHECK_EQ(get(E::kControl), 4u);
    CHECK(!(r.int2(Int2::kStatus0) & 1 << Int2::kEthernet));

    std::vector<u8> frame(200, 0x5A);
    std::copy(station.begin(), station.end(), frame.begin());
    descriptor(0x1100, 1586 | 1u << 31, 0x6018 | 1u << 31, 0x1110);
    reg(E::kRxNext, 0x1100), reg(E::kRxStatus, E::kRxActive);
    wire.arrive(frame);
    r.machine->run(33'000'000 / 100);
    CHECK_EQ(r.read<u32>(0x1100), 1586u - 203u);
    CHECK_EQ(r.read<u8>(0x601A), 8u);
    CHECK_EQ(r.read<u8>(0x601A + 199), 0x5Au);
    CHECK_EQ(r.read<u8>(0x601A + 200), 0x30u);
    CHECK_EQ(get(E::kRxStatus), 0x3000u);  // the only buffer is used up
    CHECK_EQ(get(E::kRxCurrent), 0x1100u);
}

// The EEPROM by its pins, and the settings a new one gets.
TEST(ip12_settings_are_valid_from_the_start) {
    Rig r;
    constexpr u32 aux = Hpc1::kBase + 0x1BF;
    const auto word = [&](unsigned at) {
        r.write<u8>(aux, 0);
        r.write<u8>(aux, 0x02);
        const auto clock = [&](bool bit) {
            r.write<u8>(aux, static_cast<u8>(0x02 | (bit ? 0x08 : 0)));
            r.write<u8>(aux, static_cast<u8>(0x06 | (bit ? 0x08 : 0)));
            return (r.read<u8>(aux) & 0x10) != 0;
        };
        const u32 command = 0b110u << 8 | at;
        for (int i = 10; i >= 0; --i) clock(command >> i & 1);
        u32 value = 0;
        for (int i = 0; i < 16; ++i) value = value << 1 | clock(false);
        r.write<u8>(aux, 0);
        return value;
    };
    u32 sum = 0xA5;
    for (unsigned at = 0; at < 64; ++at) {  // the PROM's own reckoning
        const u32 w = word(at);
        sum ^= at == 0x18 ? w >> 8 : (w >> 8 ^ (w & 0xFF));
        sum = (sum << 1 | sum >> 7) & 0xFF;
    }
    CHECK_EQ(word(0x18) & 0xFF, sum);
    CHECK_EQ(word(0), u32{'c'} << 8 | 0x56);
    CHECK_EQ(word(0x12 / 2), u32{'9'} << 8 | '6');
    CHECK_EQ(word(0x1C / 2) >> 8, u32{'d'});
    CHECK_EQ(word(0x7A / 2), 0x0800u);

    std::vector<u8> image = r.machine->nvram_image();
    CHECK_EQ(image.size(), 256u);
    image[0x40] ^= 1;  // damaged: left for the PROM, but for the address
    r.machine->load_nvram_image(image);
    r.machine->reset();
    CHECK(r.machine->nvram_image() == image);
}

// The DSP by a program of ours: it echoes what it records, answers a word from
// the processor through its interrupt, and moves words by DMA.
TEST(indigo_sound_plays_records_and_talks) {
    using ip12::Sound;
    Rig rig;
    std::vector<s16> played;
    double rate = 0;
    rig.machine->set_audio(
        [&](const s16* samples, std::size_t frames, unsigned voices, double r) {
            CHECK_EQ(voices, 2u);
            played.insert(played.end(), samples, samples + 2 * frames);
            rate = r;
        },
        [](s16* samples, std::size_t frames, unsigned, double) {
            for (std::size_t i = 0; i < frames; ++i) samples[2 * i] = 1000, samples[2 * i + 1] = -2000;
        });
    const auto reg = [](unsigned r) { return Hpc1::kBase + Hpc1::kSound + 4 * r; };
    const auto ram = [](u32 dsp_word) { return Sound::kMemory + 4 * dsp_word; };

    CHECK_EQ(rig.read(reg(Sound::kControl)) & Sound::kHeld, Sound::kHeld);
    rig.write<u32>(ram(7), 0xAB123456);
    CHECK_EQ(rig.read(ram(7)), 0x123456u);  // 24 bits
    CHECK_EQ(rig.read<u16>(ram(7) + 2), 0x3456);

    const u32 program[] = {
        0x08F4A2, 0x7FFF,                                          // port B: all output
        0x08F4A4, 0x6A04, 0x08F4A4, 0x2A04, 0x08F4A4, 0x6A04,      // chip register 10 = 04: plays at 44.1 kHz
        0x08F4A4, 0x6904, 0x08F4A4, 0x2904, 0x08F4A4, 0x6904,      // register 9: and records
        0x08F4A4, 0x6031, 0x08F4A4, 0x2031, 0x08F4A4, 0x6031,      // registers 0 and 1: line in, the usual level
        0x08F4A4, 0x6130, 0x08F4A4, 0x2130, 0x08F4A4, 0x6130,      //
        0x09F4BC, 0xFF, 0x09F4BD, 0xFF,                            // the volumes
        0x08F4AD, 0x3000,                                          // the serial port sends and receives
        0x09F4A0, 2, 0x09F4A1, 0x2000, 0x09F4A2, 0x0400, 0x09F4A3, 0x8007, 0x09F4A4, 3,  // two words from Y:$8007 to memory
        0x09F4A6, 0x1234,                                          // and a word for the processor
        0x0AAE87, 0xE02C,                                          // jclr #7,x:$FFEE,* (nothing received yet)
        0x08442F, 0x08C42F,                                        // x:$FFEF to x0 and back
        0x0AF080, 0xE02C,
    };
    constexpr u32 kTarget = 0x04002000;
    rig.write<u32>(Pic1::kBase + Pic1::kMemConfig0, 0x07000000 | 0x0710);  // memory also at 0x04000000
    u32 at = 0x2000;  // P:$E000
    for (u32 word : program) rig.write<u32>(ram(at++), word);
    rig.write<u32>(ram(8), 0x800001);
    rig.write<u32>(reg(Sound::kInterruptMask), 2);
    rig.write<u32>(reg(Sound::kControl), 0);
    rig.machine->run(33000 * 20);  // 20 ms

    CHECK(rig.int2(Int2::kStatus1) & 1 << Int2::kDsp);
    CHECK_EQ(rig.read(reg(Sound::kInterrupts)), 3u);
    CHECK_EQ(rig.read(reg(Sound::kHandTx)), 0x1234u);
    rig.write<u32>(reg(Sound::kInterrupts), ~2u);
    CHECK(!(rig.int2(Int2::kStatus1) & 1 << Int2::kDsp));
    CHECK_EQ(rig.read(kTarget), 0x123456u);
    CHECK_EQ(rig.read(kTarget + 4), 0x800001u);

    CHECK_EQ(rate, 44100.0);
    CHECK(played.size() > 2 * 700);
    const s16 left = played[played.size() - 2], right = played[played.size() - 1];
    CHECK((left == 1000 && right == -2000) || (left == -2000 && right == 1000));
}
