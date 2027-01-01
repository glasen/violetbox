// SPDX-License-Identifier: GPL-2.0-or-later
// The R3000 Indigo's chips, used through the machine's bus as SGI's PROM does.
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "core/endian.h"
#include "devices/dp8572.h"
#include "machine/ip12/indigo.h"
#include "mips_asm.h"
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
    explicit Rig(unsigned ram_mb = 64, std::vector<u32> prom = {kSelf, 0}) {
        ip12::Config config;
        config.ram_mb = ram_mb;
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
