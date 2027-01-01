# Violetbox architecture

Violetbox emulates several families of SGI machines, closely enough that SGI's
boot PROMs and IRIX run on them unchanged:

| Machine | Board | Code |
|---|---|---|
| Indy, Indigo², Indigo² IMPACT | IP22: MC memory controller, HPC3 and IOC2 for the devices | `src/machine/ip22/` |
| Indigo² IMPACT 10000 | IP28: the same with an R10000 and its ECC memory board | `src/machine/ip22/` |
| Onyx | Everest: IP19 (R4400) or IP25 (R10000) processor board, MC3 memory board, IO4 board | `src/machine/ip19/` |
| Indigo with the R3000 | IP12: PIC1 memory controller, HPC1 and INT2 for the devices, DSP56001 for sound | `src/machine/ip12/` |

This document says how the parts fit together and why they are built as they
are. The details are at the top of each header. How to use the program is in the
[README](../README.md).

## Guiding principles

1. **The interpreter is the reference.** Whatever makes the CPU faster (soft TLB,
   block cache, recompiler, idle skipping) must give exactly the same results,
   and all but the soft TLB can be switched off to compare.
2. **Guest memory stays in guest byte order** (big-endian). DMA, PROMs and disk
   images need no conversion; a load or store swaps the bytes once.
3. **No global state.** A machine owns its bus, memory, CPUs and devices, so tests
   can build many small ones. The only things the process shares are the pool of
   worker threads and the log.
4. **Threads are not visible to the guest.** A graphics board's work may be done on
   another thread, but whoever looks at the result waits for it first. The one
   exception is the Onyx with several processors, which are not in step on a real
   one either.
5. **The core knows no window.** Everything but `src/app/` is plain C++20 and
   Vulkan; libslirp is optional.

## Source layout

```
src/core/          scheduler, pacer, command queue, worker threads, Vulkan, logging
src/mem/           physical bus: 64 KiB pages, each host memory or a Device
src/cpu/           processor.h: what a front end sees of a processor; host_fp.h: the FPUs' arithmetic
src/cpu/r4000/     R4000 to R10000: interpreter, FPU, block cache, recompilers, disassembler
src/cpu/r3000/     R3000A and R3010A: interpreter, FPU
src/cpu/dsp56001/  the R3000 Indigo's signal processor
src/jit/           x86-64 and AArch64 instruction encoders, memory for generated code
src/devices/       chips that several machines use: SCSI, disks, Ethernet, serial, clock, keyboard
src/machine/       machine.h: what a front end sees of a machine (Machine) and its screen (Display)
src/machine/ip22/  Indy and Indigo²: chipset, sound, graphics boards; shaders in gpu/
src/machine/ip19/  Onyx: Everest boards, RealityEngine²; shaders in gpu/
src/machine/ip12/  R3000 Indigo: chipset, sound, Entry graphics
src/firmware/      the built-in PROM: ARCS calls, SGI disks and file systems, its screen
src/net/           NAT and TAP networking, the installation server and the shared folder
src/app/           command line, settings, PROM recognition, sound, terminal
src/app/qt/        the window (Qt 6)
tests/             unit tests with a small MIPS assembler; ip19_run.cpp, the Onyx without a window
tests/irix/        test programs that run inside IRIX, for the X server, OpenGL and IRIS GL
```

CMake builds these as three libraries: `vb_emu` (the machines), `vb_app` (settings
and power control) and `vb_window`. The program is `violetbox`, the unit tests are
`vb_tests`, and `vb_ip19` runs an Onyx by a script of keys, clicks and pictures.

## Machine and front end

`Machine` (`src/machine/machine.h`) is all a front end knows: run for so many
cycles, power, mouse, serial ports, CD drive, sound, network, NVRAM, and counters for
the status bar. `Display` is the picture of a graphics board. `ip22::Indy` and
`ip19::Machine` implement `Machine`.

`Session` (`src/app/session.h`) builds a machine from the `Settings`, and owns it
together with its network, pacer and NVRAM file. The window and the text console
both use it. In the window, `Emulation` runs the session on a thread of its own;
the window never touches the machine but sends it work with `post()`.

The user's machines are settings files in one folder (`src/app/machines.h`), one
complete machine each. `MachinesWindow` shows them and opens a `MainWindow` for the
one that is started, which exists as long as that machine is on. The list starts one at a
time; nothing in `MainWindow` or `Emulation` depends on that.

## The built-in PROM

Unless `--roms` names a folder with SGI's PROMs, a machine starts with the built-in one.
`firmware::Arcs` (`src/firmware/arcs.h`) is that firmware, and it runs on the host. What the guest
sees is a ROM of *gates*, one for each ARCS call: a store to the ROM's last page, which
tells the emulator the number of the call, and a loop that waits. The run loop does the
call on the registers and the memory, and goes on at the caller's return address. So a
call takes no machine time, and waiting for a key does not stop the machine's clock.

- **Tables** (calls, components, memory list, settings) lie in the ROM, only the system
  parameter block in RAM. The R10000 machines have them with 64-bit numbers.
- **Files** come from the disk image itself: `volume.h` reads the volume header, EFS and
  XFS. Of its own accord the PROM writes to a disk only to label an entirely empty one
  before an installation. With `--netinstall` it reads that folder too, without the network.
- **The screen** (`screen.h`) is drawn by the host, so it is the same with every graphics
  board, and gives way as soon as the system draws something on the board.
- **What a machine adds** is an `Arcs::Host`: names, places of the settings in the NVRAM,
  drives, console, restart. The Onyx also needs its tables of boards and processors
  (`src/machine/ip19/builtin_prom.cpp`), which IRIX takes from the PROM.
- **The R3000 Indigo is older than ARCS.** Its programs call the PROM through a table at the
  ROM's start, and its settings have other names. IRIX uses hardly any of it, as its loader has
  drivers of its own: the Ethernet address, the table of settings, changing one, and restart.
  Only those are there; a call that is missing is logged. It also finds a list of devices in
  memory, which has to name the sound.

Left out on purpose: hardware tests (nothing here can break), a PROM password (whoever has
the disk image needs none), and other boot servers (`--netinstall` does the same with less).

## Processors

One class, `R4000`, is all the 64-bit processors, told apart by `Core`:

| Core | Instructions | What differs |
|---|---|---|
| R4000, R4400 | MIPS III | direct-mapped primary caches, 48 TLB entries |
| R4600 | MIPS III | two-way primary caches, `WAIT`, no watch registers |
| R5000 | MIPS IV | as the R4600, larger caches |
| R10000 | MIPS IV | 64 TLB entries, 44-bit virtual and 40-bit physical addresses |

The 32-bit `R3000`, the first Indigo's, is a class of its own: its exceptions, TLB
and caches work differently, and at 33 MHz a plain interpreter should do. Its FPU reports
errors by an interrupt. Unlike the caches below, its data cache holds data, since SGI's PROM
tests that it keeps them when the memory changes. Both classes are a `Processor`, which is all that the front end
sees. The rest of this section is about the `R4000`.

The first Indigo's sound is made by a program that IRIX loads into a DSP56001. `Dsp56001` runs
that program as it is, in steps of 0.1 ms and whenever the main processor looks at it, by the
same clock. `ip12::Sound` is what surrounds it: shared memory, DMA, and SGI's sound chip.

What the interpreter does:

- **Exceptions are precise**, branch delay slots included, with the separate vectors for
  TLB refills. The watch registers work.
- **The FPU** calculates on the host's under the guest's rounding mode. Operands and
  results that the real chip leaves to software raise Unimplemented Operation, so that
  IRIX's own code finishes them.
- **Caches have tags but no data**, enough for the PROM's tests and `CACHE`
  instructions. Memory is therefore always coherent.

**Not modelled:** the pipeline (every instruction costs the same, but for reads from
slow devices, and the R10000 does not run out of order), the time of cache misses, and reverse-endian user mode.

### From an address to memory

```
vaddr ──► soft TLB (per mode and kind of access, 4096 entries of 4 KiB)
            hit, host memory ──► byte-swapped access           (fast path)
            hit, device      ──► Device::read / write, or its store port
            miss             ──► segment ──► the guest's TLB ──► new entry
```

- The soft TLB's tags hold the address space number, so switching processes does not
  empty it. The kernel's tags leave it out.
- Entries for stores are only made by a store that was allowed. The guest's dirty bit
  and read-only memory thus need no check on each access.
- A **store port** (`src/core/store_port.h`) lets translated code put a plain write to
  a graphics board straight into the board's queue, without a call.

### Blocks and translations

1. **Decoded blocks.** Straight-line code is decoded once and kept by its address in
   host memory, so all aliases share it. Every 4 KiB of memory has a flag "code was
   taken from here"; a write there, by a CPU or by DMA, drops the blocks. Blocks link to
   each other within their page.
2. **Translation.** A block that has run 64 times is translated together with the blocks
   of its page that it leads to (a region: up to 8 blocks, up to 32 in a busy loop).
   Register operations, memory accesses that hit the soft TLB, branches and most of
   the FPU become host code. Everything else calls the interpreter's handler. The
   guest registers used most stay in host registers.
3. **Leaving.** Translated code stops wherever the interpreter's loop would: at the next
   event, an interrupt or a change of mode.

`jit_plan.cpp` decides which registers are held, for both back ends: `jit_x64.cpp`, and
`jit_a64.cpp` for AArch64, which so far was only run under emulation. Memory for
generated code is never writable and executable through the same address.
`--debug no-jit` and `--debug no-block-cache` switch the layers off.

### Loops that only wait

- **Idle loops.** If two passes of a loop end with the same registers, stored the same
  values and had no other effect, every further pass will too. The loop is then skipped,
  in whole passes, up to the next event. Devices say which of their registers can be
  read without an effect (`read_is_pure`). `--debug no-idle-skip` turns it off.
- **Delay loops** (a register counted down, nothing else) are recognised when decoded
  and charged at least the time the real CPU takes. The guest measures its delays with
  such loops, and they must not get shorter later.

## Time

The CPU's cycle counter is the master clock. Timers, clocks, video and all delays of
devices derive from it, so they always agree. Devices set `Timer`s in one `Scheduler`;
the run loop executes up to the next one that is due, so nothing is polled.

After each millisecond of guest time the `Pacer` compares it with the host's clock and
sets how many cycles an instruction costs (1/64 to 16). A fast host therefore looks
like a faster CPU, while a guest second stays a second. When the guest times
its own CPU, it runs at the real speed. The modes of `--timing` are in the
[README](../README.md#timing).

## Graphics boards

| Board | Code | What is emulated |
|---|---|---|
| Entry (Indigo) | `ip12/lg1.cpp` | the chips' registers: REX1, VC1, Bt479 |
| Newport XL (Indy, Indigo²) | `newport.cpp` | the chips' registers: REX3, VC2, XMAP9, CMAP |
| XZ, Elan, Extreme | `gr2*.cpp` | RE3 registers; the geometry engines by their commands |
| Solid, High, Maximum IMPACT | `impact*.cpp` | raster and texture registers; the geometry engines by their commands |
| RealityEngine² (Onyx) | `venice*.cpp` | the commands of the X server, OpenGL and IRIS GL |

The geometry engines of the last three run microcode that IRIX loads. It is stored but
not run: the code here does what each command makes it do. IRIX 4's IRIS GL has
commands of its own for polygons, colours and letters. IP12 and IP22 boards derive from
`GfxBoard`; the Onyx's is reached through the IO4.

**Beside the CPU.** Commands go into a `CommandQueue`, which a thread of the board's own
empties. Before anything looks at what they change, the owner calls `drain()`.
At its real speed the Newport needs no such thread: it draws at once, and
only the time the REX3 would have taken passes, for which the CPU may have to wait. The
other boards have no speed limit.

**On the host's graphics card.** The 3D of XZ, Elan, Extreme, IMPACT and RealityEngine² is
drawn with Vulkan compute shaders. What all boards share is in `src/graphics` (batches,
tiles, matrices, clipping, light) and `src/core/vulkan_card.cpp`; a board adds its memory
(`gr2_gpu.cpp`, `impact_gpu.cpp`, `venice_gpu.cpp`) and its shaders (`gr2_gpu/`, `gpu/`):

- Transforming and clipping stay on the CPU. The card gets batches of triangles, lines and
  pixels in window coordinates. `geometry.comp` lights and sets up triangles that lie
  wholly in view; the light on all else is worked out on the CPU.
- `small.comp` and `large.comp` sort them into tiles of 8 x 8 pixels; `draw.comp` then
  draws each tile, its items in their order.
- Pixels exist twice, in host memory and on the card. For each part it is known which
  copy is newer, and only parts that both sides use are copied.
- The software drawing is the reference. The shaders may differ from it by a rounding. It
  draws in the unit tests, where the two are compared, and what the shaders cannot:
  the overlay planes of GR2 and IMPACT, detail textures and drawing into both buffers at once, and IRIS GL's
  full-screen mode. If the card fails while a machine runs, it takes over.

A change to how something is drawn has to be made in both, the C++ code and the shader.

## The Onyx's processors

Up to four processors share the bus and one scheduler. None gets more than 100 µs
ahead of the others. While IRIX is still starting them it is 0.5 µs, as the
start depends on their timing.

Every millisecond it is decided anew how they run. If two or more have work, and the
host has more cores than the Onyx has processors, each runs on its own thread.
Otherwise they take turns on one thread, which is cheaper and repeats exactly.
While they run side by side, only one at a time may use the devices, and code pages that one
writes are reported to the others.

## Storage and network

- **Disks and CDs** are raw images of 512-byte blocks. IRIX's CDs are not ISO 9660 but
  have an SGI volume header and an EFS file system. `ScsiDisk` is the drive; the
  controller is a WD33C93 (IP22) or a WD33C95A (Onyx).
- **Networking** goes through `NetBackend`: NAT with libslirp or a Linux TAP
  interface.
- **The installation server** (BOOTP, TFTP and rsh) and **the shared folder** (NFS version 3)
  are part of the program. They answer as 10.0.2.2 by taking the guest's packets before
  libslirp sees them. They need no rights on the host, only the guest reaches
  them, and nothing outside their folder can be reached.

## Tests

`vb_tests` builds small machines and runs short programs on them. The same MIPS code runs
with and without the block cache and the recompiler, and drawing with and without the
thread; the results must be the same. `vb_ip19` starts a whole Onyx.
The tests take two minutes one after the other; `vb_tests 1/4` to `4/4` can run at the
same time.

Whether a board draws what IRIX means is checked inside IRIX: see
[tests/irix](../tests/irix/README.md).

## Legal

Violetbox is GPL-2.0-or-later; the files for XZ, Elan and Extreme (`gr2*`) were written after
those of the IRIS emulator and carry its BSD-3-Clause licence as well. Violetbox does
not ship SGI's PROMs or IRIX; users supply their own. GPL-compatible sources (Linux,
NetBSD, MAME's GPL-licensed code) may be consulted and adapted with attribution.
