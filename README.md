# Violetbox

An open-source emulator for the SGI **Indy** and **Indigo²** (IP22, and the
R10000 Indigo², IP28) and, in part, the **Onyx** (IP19, IP25): MIPS R4000, R4400, R4600, R5000 and R10000
processors, the MC/HPC3/IOC2 chipset, **Newport (REX3)** graphics and, on
the Indigo², **IMPACT** graphics, and the Onyx's **RealityEngine²**. The aim is to run the
original boot PROM and IRIX unmodified, at or above the speed of the real
machine. It runs on Linux.

It is a fork of [SiliconGhost](https://github.com/MW0MWZ/SiliconGhost) by Andy
Taylor (MW0MWZ), changed since December 2026: a Qt 6 window instead of the
Dear ImGui one, a smaller command line, more machines and graphics boards
(the R10000 Indigo², the Onyx, IMPACT, XZ, Elan and Extreme), installing IRIX over the
network, shared folders, and a faster processor and graphics emulation. The
two are separate projects: please report problems with this one here.

<p align="center">
  <img src="docs/screenshots/irix65-max-impact.png" alt="IRIX 6.5.22 on the emulated R10000 Indigo² with Maximum IMPACT: Open Inventor models of an Indigo² and a Lego dog, and hinv listing the hardware" width="100%"><br>
  <sub>IRIX 6.5.22 on the R10000 Indigo² with Maximum IMPACT graphics: OpenGL through the board's geometry engines</sub>
</p>

<table>
  <tr>
    <td width="33%"><img src="docs/screenshots/indy-prom-menu.png" alt="The Indy boot PROM's System Maintenance Menu"></td>
    <td width="33%"><img src="docs/screenshots/irix53-login.png" alt="The IRIX 5.3 graphical login on the Indy"></td>
    <td width="33%"><img src="docs/screenshots/irix53-indy.png" alt="IRIX 5.3 on the Indy running the atlantis and ideas demos, with hinv"></td>
  </tr>
  <tr>
    <td align="center"><sub>The Indy's boot PROM</sub></td>
    <td align="center"><sub>IRIX 5.3 login on Newport</sub></td>
    <td align="center"><sub>IRIS GL demos on the Indy</sub></td>
  </tr>
</table>

## Quick start

Violetbox does not include any SGI software: you need a dump of the
machine's boot PROM and, for IRIX, your own installation CDs (raw images of
the discs).

1. [Build it](#building) and start it once. It makes the folder
   `~/.local/share/violetbox`.
2. Put your PROM dump in its `roms` folder, under any name. Violetbox
   recognises it and picks the right one for each machine.
3. Open *Machine > Settings*: choose the machine, make a new NVRAM and a new
   blank disk image (the 4 GB default suits IRIX 5.3 and 6.5), and choose
   your IRIX CD image as the CD-ROM. Then power on.
4. At the System Maintenance Menu, label the disk with `fx` and install
   IRIX from the CD as on a real machine: see
   [Installing IRIX on a new disk](#installing-irix-on-a-new-disk).

To get to the PROM's menu without any disks, step 2 is all you need. The
rest of this page covers building from source and every option.

## Status

Violetbox is under active development. What works today:

- **Boot PROM:** the IP24 PROMs (5.0 and 5.3) pass their power-on tests, play the
  start-up chime and reach the System Maintenance Menu, on the serial
  console or on the Newport graphics console.
- **IRIX 5.3:** installs from its CD onto a blank disk image (labelled with
  `fx`, as on real hardware) and boots multi-user, on the serial console or
  to the graphical login and the IRIX desktop (4Dwm, Toolchest, winterm) on
  Newport, with the PS/2 keyboard and mouse. IRIS GL programs run, such as
  the flight simulator and the atlantis and ideas demos.
- **IRIX 6.5 (June 1998):** installs from its CD set (Installation Tools,
  Foundation 1 and 2, Applications, ONC3/NFS, Development Foundation and
  Libraries) onto an XFS disk, changing discs as the installer asks, and
  boots to the graphical login on Newport.
- **Audio:** what the machine plays goes to the host's sound output, with or
  without the display window, at the volume the guest sets; with
  `--audio record` it can also record from the host's audio input.
- **Networking:** the Ethernet port works (DHCP, ping, DNS, telnet, ssh,
  file transfers in both directions), through user-mode NAT on the host (no
  privileges needed) or a Linux TAP interface.
- **Indigo² (IP22 "Full House"):** with `--machine indigo2` (the teal one) and the Indigo²
  PROM (5.1), IRIX 5.3 and 6.5 boot from the same disks as on the Indy, to
  the graphical desktop on a Newport (XL) board; IRIX finds the EISA bus and
  both SCSI controllers. Up to 384 MiB of memory in three banks.
- **R10000 Indigo² (IP28):** with `--machine indigo2-r10000` and the IP28
  PROM, IRIX 6.5 (up to 6.5.22m, the last release for this machine) installs
  from its CDs and boots to the 4Dwm desktop, with keyboard, mouse,
  networking and sound. The R10000
  processor, ECC memory (up to 1 GiB) and the rest of the board are complete.
- **Maximum IMPACT graphics:** complete. The X server and 2D drawing
  work, and OpenGL programs draw through the board's geometry engines
  (lit and smooth-shaded triangles, lines, points, depth, stencil,
  blending, mipmapped textures, pixel images, bitmaps and display lists,
  polygon offset, antialiased lines and points, pixel zoom, depth and
  stencil images); several programs can share texture memory, with IRIX
  paging their textures in and out when together they need more than it
  holds.
- **Onyx (IP19, IP25):** with `--machine onyx`, one, two or four R4400 at 150 MHz or R10000 at 195 MHz, 128 or 256 MB and
  RealityEngine² graphics. IRIX 6.5.22 and 5.3 run to the desktop, with
  keyboard, mouse, SCSI disk and CD-ROM and networking, 5.3 also with sound. OpenGL and IRIS GL programs draw through
  the board, textures and multisampling included. See [The Onyx](#the-onyx).
- **CPU:** the full R4000/R4400 and R4600 (MIPS III) and R5000 (MIPS IV)
  integer and floating-point instruction sets, TLB, exceptions, 32/64-bit
  addressing and cache tag operations, with or without a secondary cache.
  IRIX 5.3 and 6.5 boot on the R4600 and the R5000.
- **Speed:** hot code is translated to x86-64 or AArch64 machine code, and idle loops
  are skipped exactly. On a modest host, IRIX runs at about one and a half
  times the speed of a 175 MHz Indy, and an idle IRIX uses about 2% of one
  host core.

See [Known limitations](#known-limitations) and the [Roadmap](#roadmap).

## Emulated hardware

| Component | Model | State |
|---|---|---|
| CPU | MIPS R4000, R4400, R4600 or R5000 (PC or SC module), FPU, 48-entry TLB | complete |
| CPU (IP28) | MIPS R10000 (MIPS IV, 64-entry TLB, primary and secondary caches) | working |
| Memory controller | MC: memory configuration, GIO bus errors | working |
| Peripheral controller | HPC3: SCSI, PBUS and Ethernet DMA | working |
| Interrupts/timers | IOC2 / INT3 (Indy), INT2 and EXTIO (Indigo²), 8254 PIT | working |
| Serial | Zilog 85C30 with the 85230's FIFOs (the IOC2's 85CX30, two ports): asynchronous mode, interrupts with acknowledge and under-service, loopback and echo | working |
| Real-time clock/NVRAM | Dallas DS1386; on the Indigo², settings in the 93CS56 serial EEPROM | working, saved as it changes |
| SCSI | WD33C93 with disk and CD-ROM targets (a second controller on the Indigo²) | working |
| EISA (Indigo²) | the bus, with no cards fitted | working |
| Graphics | Newport XL, 8 and 24 bits (REX3, VC2, XMAP9, CMAP, RAMDAC) | working |
| Graphics | XZ and, on the Indigo², Elan and Extreme (GR2: the commands of the HQ2 and GE7s, not their microcode; RE3, VC1, XMAP5, Bt457) | working |
| Graphics (Indigo²) | Solid, High and Maximum IMPACT with up to 4 MB texture memory (HQ3, one or two GE11s and RE4s, PP1, TE1, VC3, XMAP, CMAP, RAMDAC), 3D drawn by this computer's graphics card or the processor | complete |
| Keyboard / mouse | 8042-compatible PS/2 | working |
| Onyx | IP19 processor board with one, two or four R4400SC, or IP25 with R10000, MC3 memory board, IO4 board (EPC: serial ports, clock, NVRAM, Ethernet; S1 with WD33C95A SCSI), serial keyboard and mouse | working |
| Graphics (Onyx) | RealityEngine² (its commands, not its microcode), drawn by this computer's graphics card or the processor | 2D and most of OpenGL |
| Ethernet | Seeq 80C03 | working |
| Audio | HAL2 | working (playback and recording) |

## Building

You need:

- **CMake** 3.21 or later, **Ninja** (or make) and **pkg-config**;
- a **C++20 compiler**: GCC 12 or later, or Clang 15 or later;
- **Qt 6** (6.4 or later, Widgets and OpenGLWidgets) for the window;
- **SDL3** for sound and the window's key codes;
- **Vulkan** (headers, loader and the `glslc` shader compiler; optional)
  to draw the IMPACT and RealityEngine² 3D graphics on the graphics card
- **libslirp** for user-mode networking (`--net user`). Without it only
  `--net tap:NAME` is available.

On **Debian 13** or **Ubuntu 25.04 and later** (including 26.04 LTS):

```sh
sudo apt install build-essential cmake ninja-build pkg-config libsdl3-dev libslirp-dev qt6-base-dev
```

On **Fedora**:

```sh
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config SDL3-devel libslirp-devel qt6-qtbase-devel
```

Ubuntu 24.04 LTS and older releases do not package SDL3; build and install
it from source first ([SDL's build instructions](https://github.com/libsdl-org/SDL/blob/main/docs/README-cmake.md)).

Then configure and build (the first command makes the
`build` folder; run it again after installing a missing library):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build      # unit tests
```

`sudo cmake --install build` puts the program and its icon into the desktop's menu.

Check the configure output: it stops if Qt 6 or SDL3 is missing, and says if
libslirp or Vulkan was not found.

## Running

Violetbox does not include any SGI software. You need your own dumps of
the boot PROMs and, for IRIX, your own installation media.

Put your PROM dumps, under any names, in a `roms` folder: the one in the
Violetbox folder (below), or one in the folder you start it from, or one
named with `--roms`. Violetbox recognises each dump (by its checksum,
or else the version string inside it) and starts each machine with the
newest one that suits it: an Indy (IP24) PROM for the Indy, 5.3 Rev B10
(070-9101-011) or later with an R5000, 5.0 Rev B6 (070-9101-007) or later
with an R4600, an IP22 PROM for the Indigo². An Indy without a graphics
board needs a 5.3 PROM: earlier ones set up the graphics board without first
checking that one is fitted, and stop with a bus error. If there is none
that fits, it says which it needs. Dumps read with each pair of
bytes swapped are recognised and put right as they are loaded.

Started with no arguments, Violetbox opens its window with the machine
powered off: choose the NVRAM, disk and CD-ROM images and the rest in
*Machine > Settings*, then power on. The settings are kept for next time.
Given options on the command line, it powers on at once with them:

```sh
# The PROM (from ./roms), with the serial console on the terminal
build/violetbox --nvram indy.nvram --graphics none --headless

# IRIX from an installed disk, with the CD available
build/violetbox --nvram indy.nvram --disk irix.img --cdrom irix53.img --cpu r4400sc@175
```

The machines and what each can be fitted with:

| Machine | Processors (MHz) | Graphics |
|---|---|---|
| Indy | R4000PC 100, R4000SC 100, R4400SC 100/150/175/200, R4600PC 100/133, R4600SC 133, R5000PC 150, R5000SC 150/180 | XL 8-bit, XL 24-bit, XZ |
| Indigo² (teal) | R4000SC 100, R4400SC with 1 MB of secondary cache 150/175/200, with 2 MB 200/250, R4600SC 133 | XL 24-bit, XZ, the later XZ (Elan), Extreme |
| Indigo² IMPACT (purple) | R4400SC with 1 MB of secondary cache 175, with 2 MB 200/250 | Solid, High or Maximum IMPACT |
| Indigo² IMPACT 10000 (purple) | R10000 175/195 | Solid, High or Maximum IMPACT |
| Onyx | one, two or four R4400SC with 1 MB of secondary cache 150, or R10000 195 | RealityEngine² |

High and Maximum IMPACT come with 1 or 4 MB of texture memory, High IMPACT AA
(a second geometry engine) with 1 MB; Solid IMPACT has none, and IRIX draws its
textures on the processor. The same goes for the XL, XZ and Extreme boards. The
XZ has four geometry engines in the Indy and two in the Indigo², whose later XZ
(hinv: GR3-Elan) has four; the Extreme has eight. The Indy and the teal Indigo²
without graphics (sold as the Challenge S and Challenge M servers), and the Onyx
without it (the Challenge), are on the
command line only.
`r4400sc-2mb` is the R4400SC with 2 MB of secondary cache.

The options (`violetbox --help` lists them too, and `violetbox --help indy`
what that machine can be fitted with and whether its PROM is there):

| Option | Meaning |
|---|---|
| `--machine indy\|indigo2\|indigo2-impact\|indigo2-r10000\|onyx` | the machine (default Indy): `indigo2` is the teal Indigo² (IP22), `indigo2-impact` the purple Indigo² IMPACT with an R4400 (IP22; needs the 5.3 PROM), `indigo2-r10000` the Indigo² IMPACT 10000 (IP28, with its own PROM), `onyx` the Onyx (IP19; see *The Onyx*). Combinations of machine, processor, clock, graphics and memory that SGI never sold are refused with the choices that would fit: see the table below |
| `--cpu MODEL[@MHZ]` | processor module, and the clock it runs at, e.g. `r4400sc@175` (default: the machine's usual module and clock). For the Onyx also how many: `2x`, `4x`, `4xr4400sc@150` |
| `--ram MB` | memory size: 16, 32, 48, 64, 80, 96, 128, 144, 160, 192 or 256 (one or two banks of 16, 32, 64 or 128; default 64); on the Indigo² up to three banks (384); on the IP28 up to three banks of 64, 128, 256 or 512 (512 in two at most; 1024 in all); the Onyx has 128 (default) or 256 |
| `--graphics xl8\|xl24\|xz\|elan\|extreme\|solid-impact\|high-impact\|high-impact-aa\|max-impact\|none` | the machine's own board is the default: the 24-bit Newport in the Indy and the teal Indigo², Maximum IMPACT with 4 MB of texture memory in the two IMPACT models. `high-impact-1mb` and `max-impact-1mb` have 1 MB of texture memory. The Onyx has `re2`. The Indy and the teal Indigo² also run with no board (the console is then on the first serial port). The 3D graphics of the IMPACT boards and of `re2` are drawn on this computer's graphics card (Vulkan 1.2), which textured programs need to run at full speed; a colour may differ by a step here and there from what the processor draws. `BOARD,cpu` leaves the drawing to the processor, which also draws where there is no suitable card |
| `--roms DIR` | the folder with all ROM files, from which the one the machine needs is chosen (default `./roms`, else `roms` in the Violetbox folder) |
| `--nvram FILE` | NVRAM (the DS1386, and on the Indigo² the serial EEPROM), loaded at start and saved whenever the guest changes it |
| `--console graphics\|serial` | write the PROM's console setting to the NVRAM at power-on: the screen and keyboard, or serial port 1 (default: the screen, if there is a graphics board) |
| `--disk FILE` / `--cdrom FILE` | SCSI disk (ID 1) / CD-ROM (ID 4) image; repeat `--cdrom` for a set of discs |
| `--net user\|tap:NAME\|none` | Ethernet through user-mode NAT (default), a TAP interface, or none |
| `--mac ADDR` | Ethernet address stored in the NVRAM |
| `--forward [udp:]HOSTPORT:PORT` | with `--net user`, forward a port of this computer to the guest; may be repeated |
| `--share DIR[,ro]` | with `--net user`, share a folder with the guest by NFS; `,ro`: the guest cannot change it (see *Sharing a folder with the guest*) |
| `--netinstall DIR` | with `--net user`, let the guest boot and install IRIX over the network from this folder (see *Installing IRIX over the network*) |
| `--settings FILE` | start from a settings file saved by the window |
| `--timing realtime\|cycle\|max\|free` | how guest time relates to host time (see below) |
| `--audio on\|off\|record` | play the machine's audio (default), do not, or also let it record from the host's audio input |
| `--headless` | no window: both serial ports use the terminal |
| `--screenshot FILE` | save the screen as a PPM picture at the end |
| `--log LEVEL` | `error`, `warn`, `info`, `debug` or `trace`; the messages stay on the terminal |
| `--debug LIST` | settings for work on the emulator, separated by commas (`--help debug` lists them): the unfinished built-in PROM, which starts a machine without a PROM dump (`prom=builtin`), turning the speed-ups off (`no-jit`, `no-block-cache`, `no-idle-skip`), clocks no such machine shipped with (`any-clock`), running a bare-metal MIPS program instead of the PROM (`elf=FILE`), with a test device in GIO expansion slot 0 (`test-device`), and so on |

### The Onyx

It needs these ROM files in the ROM folder, under any names:

- the PROM of the processor board: IP19 for the R4400, IP25 for the R10000
  (`--cpu r10000`);
- a PROM of the IO4 board: `io4prom.bin`, as IRIX has it for updating the
  board (IRIX 6.5.22 has version 4.21, 5.3 has 3.14). Of several the newest
  is used, which starts both systems; `--debug prom=3.14` takes another;
- only for IO4 PROMs before version 4.00: the graphics board's ROM, IRIX 5.3's `GE10prom.u`.

With the built-in PROM (`--debug prom=builtin`) it needs none of them.

The Onyx has a key switch, not
a power button: shut IRIX down (`init 0`, or *System > Shut Down System* on the desktop), and the machine
goes off when it has finished. (A real one then waits in the PROM's menu for somebody to turn the key. To
get to that menu, choose *Stop for Maintenance* while it starts.)

It has one processor unless told otherwise (`--cpu 2x`, `--cpu 4xr10000`, or
*Processors* in the settings). While two or more have work, each runs on its
own thread of the host; otherwise they take turns on one.

IRIX is installed for one of the two processor boards: a disk made with the
R4400 does not start with the R10000, nor the other way round. The R10000
needs IRIX 6.2 or later.

It has the *Audio/Serial Option*, a sound board like the Indy's (without its
serial ports). IRIX's driver for it was on a CD of its own, "Audio/Serial
Option"; the IRIX 6.5.22 discs have only an update to it. For IRIX 5.3 the whole driver
is in SGI's patch 1342, but `inst` refuses the patch without that CD. By
hand: put the patch's `kdsp_a2.o` for IP19 into `/usr/cpu/sysgen/IP19boot`,
replace `dcsoRND` with `cso` in `/var/sysgen/master.d/kdsp_a2`, write the line
`VECTOR: module=kdsp_a2` into `/var/sysgen/system/audio.sm`, run `autoconfig
-f`, shut down with `init 0` and start again.

### The window

Violetbox keeps its settings in `~/.config/violetbox/settings.ini` and its
other files in `~/.local/share/violetbox` (or where `XDG_CONFIG_HOME` and
`XDG_DATA_HOME` say): the message log `violetbox.log`, and `roms`, `diskImages` and `nvram` folders for PROM
dumps, disk and CD-ROM images and NVRAM files, where the file choosers
start. Started headless, it looks for PROMs in the same `roms` folder.

Started from a terminal, the window carries on in the background and the
terminal is free again at once; its messages go to `violetbox.log`
(*Help > About* shows the path). `--log` keeps them on
the terminal, and `--headless` always runs there.

The machine's screen fills the window between a menu bar and a status bar;
the window can be resized and made full screen. The machine's sound plays
with or without the window (unless turned off), about 80 ms behind the
machine so that a busy moment on the host does not break it up. A host too
slow to draw every frame and keep the machine at real time shows fewer frames
a second instead.

- **Machine menu:** power on; the front-panel power button (the system
  shuts down and powers off, as on a real Indy); power off at once; reset;
  the volume buttons; the Settings dialog, and opening or saving a
  settings file. Settings cover everything the command-line options do.
  New blank NVRAM and disk images can be made from the dialog.
- **Media menu:** the CD-ROM drive's eject button (refused while the system
  has the disc locked in; *Force Eject* works anyway), inserting another
  disc, and the discs of the set. Ejecting from the guest (`eject` in IRIX)
  puts the next disc of the set in; Ctrl+Alt+E, or `kill -USR1` to the
  emulator, does the same.
- **View menu:** a terminal window for each serial port (the first is the
  console, IRIX's `ttyd1`), the status bar, full screen, Original Size (one
  pixel of the machine as one of the screen) and Save Screenshot (a PNG file). The terminals
  are VT100s with history (Shift+PgUp, the mouse wheel) and copy and paste
  (Ctrl+Shift+C/V). Without a graphics board the first
  one opens by itself. Only `--headless` connects the serial ports to the
  terminal Violetbox was started from.
- **Status bar:** power, disk, CD-ROM and network activity, the CPU's load
  (the time it is not idle), the pixels the Newport draws per second, and
  the CPU's speed as a multiple of the real one when busy, measured over
  its recent busy running so that it holds steady while the system idles.
  Guest clocks keep to real time however fast the CPU runs; only if the
  host cannot keep up and they fall a second or more behind does a
  "Behind" warning appear. The **Turbo** button switches a machine running
  with real-time or cycle timing to max timing (below) for a heavy job,
  and back when pressed again; with max or free timing set it is lit and
  cannot be pressed. The Onyx's front panel display is there too: the
  messages of its start, then a bar for each processor that shows how busy
  it is. IRIX 6.5 sends the bars after `chkconfig cpumeter on` and a
  restart, 5.3 always.
- **Mouse:** it is never captured. Where the system uses the board's hardware
  cursor (as IRIX's X server does), its pointer is steered to the place of the
  host's. Elsewhere the machine is told how far the host's pointer moved. All
  three buttons work. The mouse is a PS/2 wheel mouse to systems that ask for
  one (IntelliMouse, with buttons 4 and 5 as the side buttons); IRIX's driver
  does not, and the settings can send the wheel to it as the Up and Down arrow
  keys or Page Up and Page Down instead.
- **Look:** the desktop's own. On GNOME that takes Qt's GTK plugin
  (`qt6-gtk-platformtheme` on Debian and Ubuntu); without it Qt shows its plain
  style and its own file dialogs.
- **Keys kept by the window:** Ctrl+Alt+P (power button), Ctrl+Alt+E (next disc), Ctrl+Alt+F (full screen).
- **Keyboard:** keys are sent by position as a PS/2 keyboard would send
  them, including the numeric keypad and the UK keys `#~` and `\|`; IRIX's
  keyboard layout setting decides what they produce.
- **Console:** with the NVRAM's `console` set to `g` (the PROM's default on
  a machine with graphics), the PROM and IRIX use the screen; set to `d`
  they use serial port 1 (View → Serial Port 1). Choose it in Settings →
  Machine → Console or with `--console`, which write it to the NVRAM at
  power-on. Unless told otherwise, the console is the screen, or
  serial port 1 without a graphics board.

### Installing IRIX on a new disk

IRIX CDs carry an SGI volume header and an EFS file system rather than
ISO 9660, so a raw dump of the disc is used as it is. To install:

1. Create a blank (sparse) disk image, e.g. `truncate -s 2G irix.img`.
2. From the PROM's Command Monitor, run `fx` from the CD:
   `boot -f dksc(0,4,8)sashARCS dksc(0,4,7)stand/fx.ARCS --x`, then
   `repartition/rootdrive` and `label/sync`.
3. Choose *Install System Software* from the maintenance menu and install
   from the CD-ROM as on a real Indy.

With the built-in PROM (`--debug prom=builtin`) step 2 is not
needed: *Install System* in its menu, or `install` in its command monitor,
labels a disk that is entirely empty by itself. The system's partition is
marked as XFS; for an IRIX without XFS label the disk with `fx`. If there is
more than one IRIX to install, on the CD and in the folder of
[`--netinstall`](#installing-irix-over-the-network), it asks which.

For a set of discs, such as IRIX 6.5, give `--cdrom` once for each disc, in
the order the installer reads them (Installation Tools first). When the
installer asks for another disc, press Ctrl+Alt+E (or send `SIGUSR1`) until
it is in the drive; the start-up messages (`--log info`) name each disc as
it goes in. The IRIX 6.5 Base Documentation disc is a plain ISO 9660 disc to
browse, not an installer distribution, so the installer cannot open it.

Install with the graphics board present (no `--graphics none`): IRIX only
installs the kernel driver and X server of the board it finds. A disk
installed with one kind of board (Newport; XZ, Elan and Extreme; IMPACT)
therefore starts with a black screen or on the serial console with another kind:
install IRIX anew for it. To add the Newport's to a system installed without graphics, start
*Install System Software* again with the board present, install
`eoe1.sw.unix`, `eoe1.sw.gfx_lib` and `x_eoe.sw.Server`, and let it rebuild
the kernel.

### Sharing a folder with the guest

`--share DIR` (in the Qt window: *Media*, *Shared Folder*, at any time)
shares a folder of the host with the guest over its user-mode network, by an
NFS version 3 server inside the emulator. It needs no service and no rights
on the host, and only the guest can reach it. With the guest's network set
up, IRIX 6.5 opens it at `/hosts/10.0.2.2/share` without further ado; else,
as root:

```
mkdir /share
mount 10.0.2.2:/share /share
```

IRIX 5.3 needs its NFS 3 subsystem (`nfs3.sw.nfs3`) and `mount -t nfs3`.

For every start, in `/etc/fstab`: `10.0.2.2:/share /share nfs rw,bg 0 0`
(IRIX 5.3: `nfs3` in place of `nfs`).

- The guest cannot leave the folder; symbolic links in it are followed by the
  guest, in its own file system. `--share DIR,ro` keeps it from changes.
- In the guest all files belong to root, and every user may do with them what
  the emulator's user may on the host. Only root can change modes and dates.
- File names are passed on as they are; IRIX shows umlauts and other
  characters of UTF-8 names as several odd ones.
- Programs that lock files need the mount option `private`; IRIX then writes
  files with a delay, so the host sees them late.

### Installing IRIX over the network

`--netinstall DIR` serves a folder of IRIX distributions to the guest, at
10.0.2.2, without any server on the host or special rights: BOOTP and TFTP
for the PROM, and `rsh` for `inst`. It is read-only, and only the emulated
machine can reach it. The folder holds the contents of the CDs, one folder
each (their `dist`, and `stand` from the Installation Tools), here
`disc1/dist` and `disc1/stand`; the paths may be any.

1. In the PROM's Command Monitor, set the address (a new NVRAM has it already) and label a new disk with
   `fx` (`fx.64` on the R10000 Indigo², else `fx.ARCS`), then in it
   `repartition/rootdrive` and `label/sync`:
   ```
   setenv netaddr 10.0.2.15
   boot -f bootp()10.0.2.2:/disc1/stand/fx.64 --x
   ```
2. Choose *Install System Software*, then *Remote Directory*, with
   `10.0.2.2` as the host and `/disc1/dist` as the directory.
3. On a new disk the installer offers to make a file system: answer `yes`,
   then `y`, and 4096 for the block size. It then asks for the machine's
   network address: `10.0.2.15`, netmask `255.255.255.0`.
4. In `inst`, open the distributions with `from 10.0.2.2:/disc1/dist`,
   `from 10.0.2.2:/disc2/dist` and so on. For a standard system:
   `keep *`, `install standard`, then `conflicts` until there are none, and
   `go`. IRIX 6.5's SNMP package reports that `/etc/init.d/snmp` is not
   found on a new disk; choose `continue`.
5. `quit`, and let it restart the system.

The built-in PROM (`--debug prom=builtin`) needs neither step 1 nor 2: its
*Install System* finds the folders with installation tools (those with
a file `sa`, up to three levels down) and labels an empty disk. It reads only what
`--netinstall` serves, not files from other servers.

IRIX's installer has no NFS client (it is a product of its own), so it reads
the distributions through `rsh`, as it does from a real server.

### Networking

With `--net user` the Indy sits behind a NAT on 10.0.2.0/24: use 10.0.2.15
for it, 10.0.2.2 (the host) as its gateway and 10.0.2.3 as its name server.
A DHCP server on the NAT hands out these settings to systems with a DHCP
client. IRIX is configured by hand, as root:

```sh
ifconfig ec0 10.0.2.15 netmask 255.255.255.0 up
route add default 10.0.2.2 1
echo nameserver 10.0.2.3 > /etc/resolv.conf
```

These last until the next restart. To keep the address, put it in
`/etc/hosts` under the system's name (`/etc/sys_id`). To keep the default
route, on IRIX 6.5 add this line to `/etc/config/static-route.options`:

```sh
$ROUTE $QUIET add -net default 10.0.2.2
```

IRIX 5.3 has no such file: it runs `/etc/init.d/network.local`, linked as
`/etc/rc2.d/S31network` (see the comments in `/etc/init.d/network`):

```sh
#!/bin/sh
case "$1" in
start) /usr/etc/route add default 10.0.2.2 1 ;;
esac
```

```sh
chmod 755 /etc/init.d/network.local
ln -s ../init.d/network.local /etc/rc2.d/S31network
```

To find where a connection stops, check in order: `netstat -rn` (a
`default` route to 10.0.2.2), `ping 10.0.2.2` (the gateway), `ping 1.1.1.1`
(the way out) and `ping www.sgi.com` (the name server). The same notes are
under *Setting up the guest* in Settings → Network.

Connections from the host reach the guest through forwarded ports, e.g.
`--forward 2323:23` and `telnet localhost 2323`.

The name server at 10.0.2.3 passes queries to the host's first IPv4 name
server; if the host has none (only IPv6 ones), give the guest a public name
server's address instead.

With `--net tap:NAME` frames go to an existing TAP interface (created with
`ip tuntap add mode tap user $USER name tap0` and bridged or routed as your
network needs), and the Indy is configured like any machine on that network.

### Timing

The CPU's cycle counter is the master clock for every timer in the machine,
so guest clocks always agree with each other.

- **realtime** (default): guest time follows the wall clock. A fast host
  makes the CPU look faster, while a guest second stays a second.
  While the PROM or a kernel times the CPU at boot, the CPU runs at the
  real CPU's speed, and delay loops (a register counted down, nothing else)
  run at it throughout: systems calibrate their delays by timing one
  against a timer, and at the real speed enough of it is timed for the
  timer's resolution, so delays come out their real length and never short. Everything else runs as fast as
  the host allows. The Newport graphics draw at their real speed: each
  command takes the time the REX3's specification gives, and once 16 are
  waiting the CPU stands still until there is room.
  If the host falls behind (a busy start, a stall), guest time catches up
  afterwards; only a gap of more than 10 seconds, such as the host
  sleeping, is skipped.
- **cycle**: one cycle per instruction, reproducible from run to run.
- **max**: as realtime (the real CPU's speed at boot and for delay loops
  stays, keeping the guest's delays right), with graphics, disk and Ethernet
  not held to their real rates: SCSI data moves as fast as the host reads it (each
  command still takes its usual fraction of a millisecond), Ethernet carries frames at 1 Gbit/s, holding each until
  the system has a buffer for it instead of dropping it, and the memory
  controller's DMA (with which the PROM clears memory) runs 32 times as fast.
- **free**: no waiting and one cycle per instruction, with guest time
  running ahead of the wall clock; for runs of a set length and
  benchmarks.

## How it works

The CPU is an interpreter that serves as the reference implementation,
with performance layers on top that must give exactly the same results:

- a soft-TLB for fast address translation;
- a cache of decoded blocks, invalidated when code is written by the CPU or
  by DMA;
- a JIT for hot blocks (x86-64 and AArch64), with guest registers held in host
  registers and direct links between translated blocks;
- exact idle-loop skipping: a loop whose iterations leave the machine in the
  same state is fast-forwarded to the next timer or device event.

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) has the details.

## Known limitations

- Newport: CID checking (CLIPMODE's CIDMATCH) is not applied; IRIX clears
  the CID planes to one code and clips windows with the screen masks. The
  order of the antialiased-line weight table's entries is assumed (the
  specification does not give it).
- IRIX 5.3 and 6.5 are the systems it is made for and tested with; Linux has
  not been tried. (Current Debian releases no longer include
  Indy support: the Debian 10 MIPS CD carries Malta and Octeon kernels only.)
- Maximum IMPACT on the R4400 Indigo²: the IP22 PROM has no IMPACT
  console (IRIX still drives the board).
- The JIT runs on x86-64 and AArch64; elsewhere the slower block cache and interpreter run everything.

## Roadmap

- Linux/mips

## Legal

SiliconGhost, on which this is based: Copyright (C) 2026 Andy Taylor. The changes
made in this fork: Copyright (C) 2026 their authors, as the Git history names them.

Violetbox is free software, licensed under the GNU General Public License,
version 2 or (at your option) any later version; see [LICENSE](LICENSE).

It does not include SGI PROM images, IRIX or any other SGI software; users
supply their own. SGI, Indy, IRIX and related names are trademarks of their
respective owners. Violetbox is an independent project, not affiliated
with or endorsed by them.
