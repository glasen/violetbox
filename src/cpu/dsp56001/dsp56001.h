// SPDX-License-Identifier: GPL-2.0-or-later
// Motorola DSP56001, a 24-bit signal processor with three memories (programs
// in P, data in X and Y), as far as the Indigo's sound needs it: all
// instructions, both kinds of interrupt, the internal memories and tables,
// port B as plain pins, the synchronous serial port (SSI) for samples and the
// timer of the asynchronous one (SCI). Its host port is not there.
//
// Not modelled: the pipeline (a new address register counts at once), wait
// states and bus conflicts (so it is somewhat faster than the real one).
#pragma once

#include <array>
#include <span>

#include "core/types.h"

namespace vb {

class Dsp56001 {
public:
    enum Space : unsigned { kX, kY, kP };
    enum Irq : unsigned { kIrqA, kIrqB };
    // Status register
    static constexpr u32 kC = 1, kV = 2, kZ = 4, kN = 8, kU = 16, kE = 32, kL = 64;
    static constexpr u32 kMaskShift = 8, kScaleDown = 1u << 10, kScaleUp = 1u << 11, kTrace = 1u << 13, kLoop = 1u << 15;
    // Registers by their number in instructions
    enum Reg : unsigned {
        kX0 = 4, kX1, kY0, kY1, kA0, kB0, kA2, kB2, kA1, kB1, kA, kB, kR0 = 16, kN0 = 24, kM0 = 32,
        kSr = 57, kOmr, kSp, kSsh, kSsl, kLa, kLc,
    };

    // What the chip is wired to. Memory: all that is not inside the chip, with
    // Y:$FFC0-$FFFF for devices.
    class Board {
    public:
        virtual ~Board() = default;
        virtual u32 read(Space space, u16 address) = 0;
        virtual void write(Space space, u16 address, u32 value) = 0;
        virtual void port_b_changed(u16 pins) = 0;  // the output pins' levels (inputs read as 1)
        virtual u16 port_b_input() = 0;
    };

    explicit Dsp56001(Board& board);

    void reset(u16 start);  // `start`: $E000 in operating mode 2
    // Runs to the given clock (the crystal's, two to an instruction's cycle),
    // or until the board calls stop().
    void run_until(u64 clock);
    void stop() { limit_ = 0; }
    u64 clock() const { return clock_; }
    u64 instructions() const { return instructions_; }

    void set_irq(Irq line, bool level);
    // The SSI's two sides, one word per frame: its clocks are the board's.
    bool transmitting() const { return crb_ & kTransmitEnable; }
    bool receiving() const { return crb_ & kReceiveEnable; }
    u32 transmit_frame();
    void receive_frame(u32 word);

    u16 pc() const { return pc_; }
    u32 reg(unsigned number);  // as an instruction reads it
    void set_reg(unsigned number, u32 value);
    u32 read(Space space, u16 address);
    void write(Space space, u16 address, u32 value);

private:
    static constexpr u32 kReceiveEnable = 1u << 13, kTransmitEnable = 1u << 12, kTransmitIrq = 1u << 14, kReceiveIrq = 1u << 15;
    // Interrupt sources, the first first; each with an exception's vector or its own
    enum Source : unsigned { kSrcIrqA, kSrcIrqB, kSrcReceiveError, kSrcReceive, kSrcTransmitError, kSrcTransmit, kSrcTimer, kSources };
    // A register write that waits for the arithmetic beside it
    struct Move {
        unsigned reg = 0;
        u64 value = 0;
    };

    void step();
    void execute(u32 op);
    void single(u32 op);      // those without a parallel move
    void bit_or_jump(u32 op);
    void move_peripheral(u32 op);
    void move_control(u32 op);
    void parallel(u32 op);
    void arithmetic(unsigned op);
    void undefined(u32 op);
    u32 fetch() { return read(kP, pc_++); }

    u16 address(unsigned mode, unsigned reg);  // of a full effective address, without immediates
    u32 operand(Space space, unsigned ea);     // its value, or the immediate one
    void update(unsigned mode, unsigned reg);
    u16 indexed(unsigned reg, int by) const;   // the address register moved on, as its modifier says

    u64& acc(unsigned b) { return acc_[b]; }
    u64 limited(unsigned b, bool two_words);
    u64 long_read(unsigned l);
    void finish_move(const Move& m);

    void set_flags(u32 mask, u32 value) { sr_ = (sr_ & ~mask) | value; }
    void result_flags(u64 v);  // E, U, N, Z
    u64 add(u64 a, u64 b, u32 carry, u32& flags) const;
    u64 subtract(u64 a, u64 b, u32 borrow, u32& flags) const;
    u64 shift_left(u64 a, u32& flags) const;
    u64 rounded(u64 v) const;
    bool condition(unsigned cc) const;

    void push(u32 high, u32 low);
    void begin_loop(u32 count);
    void end_loop();
    void jump_to_subroutine(u16 to);
    void update_sources();
    bool take_interrupt();

    u32 read_peripheral(u16 address);
    void write_peripheral(u16 address, u32 value);
    void drive_port_b();

    Board& board_;
    std::array<u64, 2> acc_{};  // A and B, 56 bits
    std::array<u32, 4> in_{};   // x0, x1, y0, y1
    std::array<u16, 8> r_{}, n_{}, m_{};
    u32 sr_ = 0, omr_ = 0;
    u16 pc_ = 0, la_ = 0, lc_ = 0;
    unsigned sp_ = 0;
    std::array<std::array<u16, 2>, 16> stack_{};
    std::array<u32, 256> x_{}, y_{};
    std::array<u32, 512> p_{};

    u64 clock_ = 0, limit_ = 0, instructions_ = 0;
    bool jumped_ = false, waiting_ = false;
    bool in_vector_ = false;     // running an interrupt's two words
    unsigned vector_level_ = 0;  // and at this level
    u16 vector_return_ = 0;
    u32 sources_ = 0;            // that ask, by Source
    std::array<bool, 2> irq_level_{}, irq_edge_{};

    // Peripherals
    u32 ipr_ = 0, bcr_ = 0, cra_ = 0, crb_ = 0, ssi_status_ = 0, tx_ = 0, rx_ = 0, scr_ = 0, sccr_ = 0;
    u16 pbd_ = 0, pbddr_ = 0, pbc_ = 0, pcc_ = 0, pcddr_ = 0, pcd_ = 0;
    u64 timer_next_ = ~u64{0};
    bool timer_due_ = false, warned_ = false;
};

}  // namespace vb
