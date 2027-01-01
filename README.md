# Violetbox

Violetbox emulates the Silicon Graphics workstations **Indigo**, **Indy**, **Indigo²**
and **Onyx** on Linux, with their graphics boards. It runs IRIX 5.3 and 6.5 unmodified,
and 4.0.5 on the Indigo: the desktop, sound, networking, and OpenGL and IRIS GL programs. A boot PROM is
built in; SGI's original PROMs work too.

<p align="center">
  <img src="docs/screenshots/irix65-onyx.png" alt="IRIX 6.5.22 on the emulated Onyx with RealityEngine²: the town of OpenGL Performer and hinv listing the hardware" width="100%"><br>
  <sub>IRIX 6.5.22 on the Onyx with four processors and RealityEngine²: the town of OpenGL Performer</sub>
</p>

<p align="center">
  <img src="docs/screenshots/irix53-onyx-fsn.png" alt="IRIX 5.3 on the emulated Onyx with RealityEngine²: fsn shows /usr/lib as a landscape, a spotlight on the file libInventor.so.2" width="100%"><br>
  <sub>“It's a UNIX system! I know this!”</sub>
</p>

<table>
  <tr>
    <td width="50%"><img src="docs/screenshots/irix65-max-impact.png" alt="IRIX 6.5.22 on the R10000 Indigo² with Maximum IMPACT: two Open Inventor models and hinv"></td>
    <td width="50%"><img src="docs/screenshots/irix53-indy.png" alt="IRIX 5.3 on the Indy: the atlantis and ideas demos and hinv"></td>
  </tr>
  <tr>
    <td align="center"><sub>IRIX 6.5.22 on the R10000 Indigo², Maximum IMPACT</sub></td>
    <td align="center"><sub>IRIX 5.3 on the Indy: IRIS GL demos</sub></td>
  </tr>
</table>

<table>
  <tr>
    <td width="50%"><img src="docs/screenshots/irix40-indigo.png" alt="IRIX 4.0.5F on the R3000 Indigo with Elan graphics: hinv and the demos insect, bongo and powerflip"></td>
    <td width="50%"><img src="docs/screenshots/irix53-login.png" alt="The graphical login of IRIX 5.3"></td>
  </tr>
  <tr>
    <td align="center"><sub>IRIX 4.0.5F on the R3000 Indigo, Elan</sub></td>
    <td align="center"><sub>The login of IRIX 5.3</sub></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/onyx-builtin-prom.png" alt="The menu of Violetbox's built-in PROM on an Onyx with four R10000 processors, RealityEngine2 with RM5 raster boards and 1 GB of memory"></td>
    <td><img src="docs/screenshots/indy-prom-menu.png" alt="The menu of Violetbox's built-in PROM on the Indy"></td>
  </tr>
  <tr>
    <td align="center"><sub>The built-in PROM on the largest Onyx</sub></td>
    <td align="center"><sub>The built-in PROM on the Indy</sub></td>
  </tr>
</table>

Violetbox began in December 2026 as a fork of
[SiliconGhost](https://github.com/MW0MWZ/SiliconGhost) by Andy Taylor (MW0MWZ)
and is a separate project: please report problems with it here, not there. New
since then are the R10000 Indigo², the Onyx, the graphics boards beyond the
Newport, drawing on the PC's graphics card, network installation, shared folders,
the Qt window and a faster processor emulation.

**Contents:** [Download](#download) · [Quick start](#quick-start) · [What works](#what-works) ·
[Building](#building) · [Running](#running) · [The Onyx](#the-onyx) ·
[The window](#the-window) · [Installing from CD](#installing-irix-on-a-new-disk) ·
[Installing over the network](#installing-irix-over-the-network) ·
[Shared folder](#sharing-a-folder-with-the-guest) · [Networking](#networking) ·
[Timing](#timing) · [Limitations](#known-limitations) · [Legal](#legal)

## Download

The [latest release](https://github.com/glasen/violetbox/releases/latest) has, for PCs with
a 64-bit Intel or AMD processor:

| File | For |
|---|---|
| `violetbox-ubuntu26.04-amd64.deb` | Ubuntu 26.04 |
| `violetbox-ubuntu24.04-amd64.deb` | Ubuntu 24.04 |
| `violetbox-x86_64.AppImage` | other distributions of 2024 or later; runs without installing |

Install a package with a double click or with `sudo apt install ./violetbox-ubuntu26.04-amd64.deb`;
Violetbox is then in the desktop's menu. Make the AppImage executable (in its properties, or with
`chmod +x`) and start it.

## Quick start

All you need for IRIX is your own installation CDs. Violetbox has its own boot
PROM, so no dump of SGI's is needed.

1. [Download](#download) or [build](#building) it and start it.
2. Press *New...*: give the machine a name and choose its kind; 4 GB for the
   hard disk suits both versions of IRIX. Press *Start*, and the PROM's menu
   appears.
3. Install IRIX, either [from CD images](#installing-irix-on-a-new-disk) or
   [over the network](#installing-irix-over-the-network) from a folder with
   the CDs' contents, which saves changing discs.

## What works

| Machine | Processors | Graphics boards | IRIX |
|---|---|---|---|
| Indigo | R3000 | Entry (LG1), Elan | 4.0.5F, 5.3 |
| Indy | R4000, R4400, R4600, R5000 | Newport XL (8 and 24 bits), XZ | 5.3, 6.5 |
| Indigo² (teal) | R4000, R4400, R4600 | Newport XL, XZ, Elan, Extreme | 5.3, 6.5 |
| Indigo² IMPACT (purple) | R4400 | Solid, High and Maximum IMPACT | 5.3 (SGI's IMPACT edition), 6.5 |
| Indigo² IMPACT 10000 (purple) | R10000 | Solid, High and Maximum IMPACT | 6.5 |
| Onyx | one, two or four R4400 or R10000 | RealityEngine² | 5.3 (R4400 only), 6.5 |

These versions of IRIX were installed from scratch with every board in this table.
On each of them the desktop comes up, and test programs that draw through the X
server, OpenGL and IRIS GL and read the pixels back give the right picture, but
for a few faults of IRIX's own. Viewperf's scenes match pictures drawn by a PC (not
tried on the Indigo). On the Indigo, SGI's demos and media programs were tried too, and
sound files come out exactly as they are stored.

**Which IRIX?** Take 6.5.22, the last release for all these machines but the
Indigo, unless you need 5.3 for old software. The Indigo's last one is 5.3; 4.0.5F shows
how it was when new, but has no OpenGL. With 5.3, Solid IMPACT has textures only after
SGI's patch 1332. [More about each machine](docs/IRIX-FINDINGS.md#which-irix-for-which-machine).

- **Drawing on the PC's graphics card:** the 3D of XZ, Elan, Extreme, the IMPACT
  boards and the RealityEngine² is drawn with Vulkan. IMPACT and RealityEngine²
  need a graphics card with Vulkan 1.2; the others are drawn on the processor
  without one.
- **Speed:** hot code is translated to the PC's machine code, and the machine's
  clock keeps the PC's time. The emulated processors generally run faster
  than the originals; `hinv` still shows the real clock.
- **Sound** plays on the PC, and can be recorded from it. The Onyx needs SGI's
  driver for it, [a small download](#the-onyx).
- **Network:** NAT without any rights on the PC, or a TAP interface; port
  forwarding; a [shared folder](#sharing-a-folder-with-the-guest) by NFS.

## Emulated hardware

| Part | Model |
|---|---|
| Processors | R3000A (MIPS I), R4000, R4400, R4600 (MIPS III), R5000 (MIPS IV), R10000 (MIPS IV), with FPU, TLB and caches |
| Indigo board | PIC1 memory controller, HPC1, INT2, DSP56001 sound, DP8572 clock, 93CS56 settings memory, serial keyboard and mouse |
| Indy, Indigo² boards | MC memory controller, HPC3, IOC2 (Indy) or INT2 with EXTIO (Indigo²), 8254 timers, EISA bus without cards (Indigo²), ECC memory (IP28) |
| Entry (LG1) | REX1, VC1, Bt479 |
| Newport XL | REX3, VC2, XMAP9, CMAP, RAMDAC |
| XZ, Elan, Extreme | the commands of the HQ2 and GE7s (not their microcode), RE3, VC1, XMAP5, Bt457 |
| Solid, High, Maximum IMPACT | HQ3, one or two GE11s and RE4s, PP1, TE1, VC3, XMAP, CMAP, RAMDAC, up to 4 MB of texture memory |
| Onyx | IP19 (R4400) or IP25 (R10000) processor board, MC3 memory board, IO4 board with EPC and S1, RealityEngine² (its commands, not its microcode), serial keyboard and mouse, front panel display |
| SCSI | WD33C93 or WD33C95A, with disk and CD-ROM drives |
| Other | HAL2 sound, Seeq 80C03 Ethernet, Zilog 85C30 serial ports, PS/2 keyboard and mouse, DS1386 clock and settings memory (Indigo²: also the 93CS56) |

## Building

You need:

- **CMake** 3.21 or later, **Ninja** (or make) and **pkg-config**;
- a **C++20 compiler**: GCC 12 or later, or Clang 15 or later;
- **Qt 6** (6.4 or later, Widgets and OpenGLWidgets) for the window;
- **SDL3** for sound and the window's key codes;
- **Vulkan** (headers, loader and the `glslc` shader compiler) to draw the
  3D of XZ, Elan, Extreme, IMPACT and RealityEngine² on the graphics card;
- **libslirp** (optional) for `--net user`, on which shared folders, network
  installation and port forwarding rest. Without it only `--net tap:NAME` is
  available.

On **Debian 13** or **Ubuntu 25.04 and later** (including 26.04 LTS):

```sh
sudo apt install build-essential cmake ninja-build pkg-config libsdl3-dev libslirp-dev libvulkan-dev glslc qt6-base-dev
```

On **Fedora**:

```sh
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config SDL3-devel libslirp-devel vulkan-loader-devel vulkan-headers glslc qt6-qtbase-devel
```

Ubuntu 24.04 LTS and older releases do not package SDL3; build and install
it from source first ([SDL's build instructions](https://github.com/libsdl-org/SDL/blob/main/docs/README-cmake.md);
[packaging/sdl3.sh](packaging/sdl3.sh) does it for the release).

Then configure and build (the first command makes the
`build` folder; run it again after installing a missing library):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build      # unit tests, some minutes
```

`sudo cmake --install build` puts the program and its icon into the desktop's menu.

**Releases** are made by [GitHub Actions](.github/workflows/release.yml): set the version in
`CMakeLists.txt`, then push a tag such as `v1.0` whose message is the release's text. The
packages are built, tried on fresh systems and published.

Check the configure output: it stops if Qt 6, SDL3 or Vulkan is missing, and says if
libslirp was not found.

## Running

Violetbox does not include any SGI software: for IRIX you need your own
installation media. The machines start with Violetbox's built-in PROM, which
stands in for SGI's: it shows a menu, starts and installs IRIX, and has a command
monitor (`help` lists its commands).

To use SGI's own PROMs instead, put your dumps, under any names, in a folder and
name it with `--roms` or in the machine's settings. Violetbox recognises each dump
(by its checksum, or else the version string inside it) and starts each machine
with the newest one that suits it: an Indy (IP24) PROM for the Indy, 5.3 Rev B10
(070-9101-011) or later with an R5000, 5.0 Rev B6 (070-9101-007) or later
with an R4600, an IP22 PROM for the Indigo² (5.3 for IMPACT), an IP12 PROM for the
Indigo. An Indy without a
graphics board needs a 5.3 PROM: earlier ones set up the graphics board without
first checking that one is fitted, and stop with a bus error. If there is none
that fits, it says which it needs. Dumps read with each pair of
bytes swapped are recognised and put right as they are loaded.

Started with no arguments, Violetbox opens the list of your machines, each with
its own settings, disk and NVRAM: see [The window](#the-window). Given options on
the command line, it powers a machine on at once with them:

```sh
# A machine of the list
build/violetbox --settings "My Indy"

# The built-in PROM, with the serial console on the terminal
build/violetbox --nvram indy.nvram --graphics none --headless

# The same with SGI's PROM, from a folder with dumps
build/violetbox --roms roms --nvram indy.nvram --graphics none --headless

# IRIX from an installed disk, with the CD available
build/violetbox --nvram indy.nvram --disk irix.img --cdrom irix53.img --cpu r4400sc@175
```

The machines and what each can be fitted with:

| Machine | Processors (MHz) | Graphics |
|---|---|---|
| Indigo | R3000A 33 | Entry (LG1), Elan |
| Indy | R4000PC 100, R4000SC 100, R4400SC 100/150/175/200, R4600PC 100/133, R4600SC 133, R5000PC 150, R5000SC 150/180 | XL 8-bit, XL 24-bit, XZ |
| Indigo² (teal) | R4000SC 100, R4400SC with 1 MB of secondary cache 150/175/200, with 2 MB 200/250, R4600SC 133 | XL 24-bit, XZ, the later XZ (Elan), Extreme |
| Indigo² IMPACT (purple) | R4400SC with 1 MB of secondary cache 175, with 2 MB 200/250 | Solid, High or Maximum IMPACT |
| Indigo² IMPACT 10000 (purple) | R10000 175/195 | Solid, High or Maximum IMPACT |
| Onyx | one, two or four R4400SC with 1 MB of secondary cache 150, or R10000 195 | RealityEngine² with RM4 or RM5 raster boards |

High and Maximum IMPACT come with 1 or 4 MB of texture memory, High IMPACT AA
(a second geometry engine) with 1 MB; Solid IMPACT has none, and neither have the Entry, XL, XZ,
Elan and Extreme boards: there IRIX computes textures on the processor (on Solid
IMPACT, 5.3 has textures only with patch 1332). The
XZ has four geometry engines in the Indy and two in the Indigo², whose later XZ
(hinv: GR3-Elan) has four; the Extreme has eight. The Indy and the teal Indigo²
without graphics (sold as the Challenge S and Challenge M servers), and the Onyx
without it (the Challenge), are on the
command line only.
`r4400sc-2mb` is the R4400SC with 2 MB of secondary cache.

The options (`violetbox --help` lists them too, and `violetbox --help indy`
what that machine can be fitted with and which PROM it starts with):

| Option | Meaning |
|---|---|
| `--machine indy\|indigo2\|indigo2-impact\|indigo2-r10000\|onyx\|indigo` | the machine (default Indy): `indigo2` is the teal Indigo² (IP22), `indigo2-impact` the purple Indigo² IMPACT with an R4400 (IP22), `indigo2-r10000` the Indigo² IMPACT 10000 (IP28), `onyx` the Onyx (IP19 or IP25; see *The Onyx*), `indigo` the Indigo with the R3000 (IP12). Combinations of machine, processor, clock, graphics and memory that SGI never sold are refused with the choices that would fit: see the table above |
| `--cpu MODEL[@MHZ]` | processor module, and the clock it runs at, e.g. `r4400sc@175` (default: the machine's usual module and clock). For the Onyx also how many: `2x`, `4x`, `4xr4400sc@150` |
| `--ram MB` | memory size: 16, 32, 48, 64, 80, 96, 128, 144, 160, 192 or 256 (one or two banks of 16, 32, 64 or 128; default 64); on the Indigo² up to three banks (384); on the IP28 up to three banks of 64, 128, 256 or 512 (512 in two at most; 1024 in all); the Onyx has 128 (default), 256, 512 or 1024; the Indigo 8 to 96 in up to three banks of 8, 16 or 32 |
| `--graphics xl8\|xl24\|xz\|elan\|extreme\|solid-impact\|high-impact\|high-impact-aa\|max-impact\|none` | the machine's own board is the default: the 24-bit Newport in the Indy and the teal Indigo², Maximum IMPACT with 4 MB of texture memory in the two IMPACT models. `high-impact-1mb` and `max-impact-1mb` have 1 MB of texture memory. The Indigo has `elan` (default) or `lg1`, the Entry graphics. The Onyx has `re2`, with RM4 raster boards and their 4 MB of texture memory, or `re2-rm5` with 16 MB. The Indy and the teal Indigo² also run with no board (the console is then on the first serial port). The 3D graphics of the IMPACT boards and the RealityEngine² are drawn on this computer's graphics card; without one that has Vulkan 1.2 these machines do not start |
| `--roms DIR` | start with SGI's PROM, not the built-in one: a folder with ROM files, from which the one the machine needs is chosen |
| `--nvram FILE` | NVRAM (the DS1386, and on the Indigo² the serial EEPROM), loaded at start and saved whenever the guest changes it. A text file like the settings', with the machine's type, a checksum and the contents in base64. An Indy takes an Indigo²'s and the other way round, an Onyx only an Onyx's, an Indigo only an Indigo's |
| `--console graphics\|serial` | write the PROM's console setting to the NVRAM at power-on: the screen and keyboard, or serial port 1 (default: the screen, if there is a graphics board) |
| `--disk FILE` / `--cdrom FILE` | SCSI disk (ID 1) / CD-ROM (ID 4) image; repeat `--cdrom` for a set of discs |
| `--net user\|tap:NAME\|none` | Ethernet through user-mode NAT (default), a TAP interface, or none |
| `--mac ADDR` | Ethernet address stored in the NVRAM |
| `--forward [udp:]HOSTPORT:PORT` | with `--net user`, forward a port of this computer to the guest; may be repeated |
| `--share DIR[,ro]` | with `--net user`, share a folder with the guest by NFS; `,ro`: the guest cannot change it (see *Sharing a folder with the guest*) |
| `--netinstall DIR` | with `--net user`, let the guest boot and install IRIX over the network from this folder (see *Installing IRIX over the network*) |
| `--settings NAME` | start this machine of the window's list, or the one a settings file describes; other options override its settings |
| `--timing realtime\|cycle\|max\|free` | how guest time relates to host time (see below) |
| `--audio on\|off\|record` | play the machine's audio (default), do not, or also let it record from the host's audio input |
| `--headless` | no window: both serial ports use the terminal |
| `--screenshot FILE` | save the screen as a PPM picture at the end |
| `--log LEVEL` | `error`, `warn`, `info`, `debug` or `trace`; the messages stay on the terminal |
| `--debug LIST` | settings for work on the emulator, separated by commas (`--help debug` lists them): turning the speed-ups off (`no-jit`, `no-block-cache`, `no-idle-skip`), clocks no such machine shipped with (`any-clock`), running a bare-metal MIPS program instead of the PROM (`elf=FILE`), with a test device in GIO expansion slot 0 (`test-device`), and so on |

### The Onyx

It starts with the built-in PROM. To use SGI's, `--roms` needs these files, under any names:

- the PROM of the processor board: IP19 for the R4400, IP25 for the R10000
  (`--cpu r10000`);
- a PROM of the IO4 board: `io4prom.bin`, as IRIX has it for updating the
  board (IRIX 6.5.22 has version 4.21, 5.3 has 3.14). Of several the newest
  is used, which starts both systems; `--debug prom=3.14` takes another;
- only for IO4 PROMs before version 4.00: the graphics board's ROM, IRIX 5.3's `GE10prom.u`.

Installing IRIX 5.3 on the Onyx with the built-in PROM ends with an error from `flashio`:
the PROM version it brings for the IO4 board is older than the one the board names. That is
harmless; go on with `quit`.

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
Option", so the Onyx has no sound until you install it. The CD's packages are at
[SGI Depot](http://www.sgidepot.co.uk/depot/): `aso_1.3_6.5.tar` for IRIX 6.5
(R4400 and R10000) and `aso_1.2_5.3.tar` for IRIX 5.3 (R4400).

1. Unpack the file and bring its `dist` folder to the Onyx, for example through a
   [shared folder](#sharing-a-folder-with-the-guest).
2. For IRIX 6.5.22, copy the three `aso_audio_6522m` files from `dist/unbundled`
   on overlay disc 2 of 3 into the same folder. `inst` refuses the driver without this update.
3. As root, run `inst -f` with the folder's path, then `keep *`,
   `install aso_audio.sw.audio_kern`, `go` and `quit`.
4. Restart. `hinv` then lists an "Iris Audio Processor".

Leave out the serial ports' part, `aso.sw.ser`. IRIX 5.3 does not need
patch 1342 for sound.

### The window

The window is laid out like VirtualBox's: a toolbar, your machines on the left, and
on the right the details of the selected one with a preview of its screen. A click on a
heading there opens that page of the settings. **Start** runs the machine in a window
of its own, which closes when the machine powers off; one runs at a time. The list
stays open, and if you close it, Violetbox ends with the machine.

- **New** makes a machine with a new disk, an existing image or none, and an NVRAM.
- **Copy** makes another machine with the same settings and copies of the NVRAM
  and, unless you leave it out, the hard disk. Empty parts of a disk image take no space
  in the copy either. Two machines never share a disk or an NVRAM. The same
  machine cannot run twice either, not even with Violetbox opened twice.
- **Settings** covers everything the command-line options do, and the machine's name.
- **Delete** moves the machine's settings to the trash. Its disk and NVRAM are
  kept, unless you choose to move them there too.

Violetbox keeps each machine's settings in `~/.config/violetbox/machines/NAME.ini` and its
other files in `~/.local/share/violetbox` (or where `XDG_CONFIG_HOME` and
`XDG_DATA_HOME` say): the message log `violetbox.log`, and `diskImages` and `nvram`
folders for disk and CD-ROM images and NVRAM files, where the file choosers start.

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

- **Machine menu:** the front-panel power button (the system
  shuts down and powers off, as on a real Indy); power off at once; reset;
  the volume buttons; the Settings dialog, whose changes mostly take effect at
  the next start.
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
2. Start the machine with it and the CD, and choose *Install System* in the PROM's
   menu (or `install` in its command monitor). A disk that is entirely empty is
   labelled at once, its system partition as XFS; for an IRIX without XFS label the
   disk with `fx`. If there is more than one IRIX to install, on the CD and in the
   folder of [`--netinstall`](#installing-irix-over-the-network), it asks which.

IRIX 4.0.5 on the Indigo expects a partition of its own for `/usr` and offers to make a
file system on `/dev/dsk/dks0d1s6`. The disk labelled by the PROM has none: answer `no`,
and everything goes on the first one. IRIX 4 cannot switch the machine off: shut it
down, then close the window.

On the Indigo, IRIX 5.3 records from the microphone unless told otherwise, which is mono;
choose *Line* in its Audio Panel for stereo. The games `shadow` and `dog` start only
after the `#` before `sgi-dogfight` in `/etc/services` is removed.

With SGI's PROM label the disk yourself: from its Command Monitor run `fx` from the CD,
`boot -f dksc(0,4,8)sashARCS dksc(0,4,7)stand/fx.ARCS --x` (Indigo: `sashIP12` and `fx.IP12`), then in it
`repartition/rootdrive` and `label/sync`. Then choose *Install System Software*
and install from the CD-ROM as on a real Indy.

For a set of discs, such as IRIX 6.5, give `--cdrom` once for each disc, in
the order the installer reads them (Installation Tools first). When the
installer asks for another disc, press Ctrl+Alt+E (or send `SIGUSR1`) until
it is in the drive; the start-up messages (`--log info`) name each disc as
it goes in. The IRIX 6.5 Base Documentation disc is a plain ISO 9660 disc to
browse, not an installer distribution, so the installer cannot open it.

Install with the graphics board present (no `--graphics none`): IRIX only
installs the kernel driver and X server of the board it finds. A disk
installed with one kind of board (Entry; Newport; XZ, Elan and Extreme; IMPACT)
therefore starts with a black screen or on the serial console with another kind:
install IRIX anew for it. To add the Newport's to a system installed without graphics, start
*Install System Software* again with the board present, install
`eoe1.sw.unix`, `eoe1.sw.gfx_lib` and `x_eoe.sw.Server`, and let it rebuild
the kernel.

### Sharing a folder with the guest

`--share DIR` (in the window: *Media > Shared Folder*, at any time)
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

1. Choose *Install System* in the PROM's menu, or `install` in its command monitor.
   It finds the folders with installation tools (those with a file `sa`, up to
   three levels down), asks which if there are several, and labels an empty disk.
2. On a new disk the installer offers to make a file system: answer `yes`,
   then `y`, and 4096 for the block size. It then asks for the machine's
   network address: `10.0.2.15`, netmask `255.255.255.0`.
3. In `inst`, open the distributions with `from 10.0.2.2:/disc1/dist`,
   `from 10.0.2.2:/disc2/dist` and so on. For a standard system:
   `keep *`, `install standard`, then `conflicts` until there are none, and
   `go`. IRIX 6.5's SNMP package reports that `/etc/init.d/snmp` is not
   found on a new disk; choose `continue`.
4. `quit`, and let it restart the system.

With SGI's PROM, step 1 is longer. In its Command Monitor set the address and label a
new disk with `fx` (`fx.64` on the R10000 Indigo², else `fx.ARCS`), then in it
`repartition/rootdrive` and `label/sync`:

```
setenv netaddr 10.0.2.15
boot -f bootp()10.0.2.2:/disc1/stand/fx.64 --x
```

Then choose *Install System Software* and *Remote Directory*, with `10.0.2.2` as the host
and `/disc1/dist` as the directory.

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

- **Graphics speed:** only the Newport boards draw at the speed of the real ones.
  Entry, XZ, Elan, Extreme, IMPACT and RealityEngine² draw as fast as the PC can.
- **Newport:** windows are not checked by their CID planes (IRIX does not depend on
  it), and the order of the weights for smooth lines is an assumption.
- **Onyx:** always 60 Hz and at most 1280 x 1024; the fields of stereo formats
  appear one below the other. Missing are the sound option's serial ports, the
  parallel port and the hardware's error registers.
- **[Faults of IRIX](docs/IRIX-FINDINGS.md)** look like the emulator's: 5.3 and its patches 1332 and 1826
  have several in OpenGL, IRIS GL and the X server that 6.5.22 does not have, and 4.0.5F
  on the Indigo one in the X server.
- **[SGI's patches](docs/IRIX-PATCHES.md)** for 5.3 and 6.5.22, and what they solve
- **Nothing was compared with a real machine:** the emulation follows SGI's
  documents and what IRIX and its programs expect.
- Other systems than IRIX have not been tried.

### SGI's hardware tests on the Indigo

IRIX comes with `ide`, SGI's program for finding broken parts in a real machine. It
runs without IRIX and checks the machine chip by chip. In Violetbox some of its tests
for the Indigo (tried: the one of IRIX 5.3) report a hardware failure. **Nothing is
broken then:** a failure means that the emulation differs from the real chip in a
detail, and IRIX 4.0.5F and 5.3 install and run without these.

| Test | Result | Why |
|---|---|---|
| Interrupts, address translation (TLB), clock, timers, serial chips, settings memory | passes | |
| LG1 graphics (a set of its own) | passes | |
| Memory, 0-4 MB | reports exceptions | The test overwrites a part of its own program and calls it again. On the real machine the processor's instruction cache still holds that part; Violetbox runs programs from memory. The emulated memory is fine. |
| HPC1 buffers | fails | The test writes straight into the chip's buffers for SCSI, Ethernet and the parallel port and reads them back. In Violetbox data goes to and from memory without them. |
| Graphics DMA registers, Ethernet timer | reports errors | Two work registers of the memory controller and a timer of the HPC1 are missing. |
| Floating point | fails near its end | Most of it passes. It seems to stop where the unused half of a register pair matters, which MIPS leaves undefined. |
| Serial ports, external | fails | It needs a loopback plug in the port. |

These are left as they are: modelling them would make the Indigo slower (the
instruction cache) or serve only the test. The tests that follow the memory test have
not been tried.

## Legal

SiliconGhost, on which this is based: Copyright (C) 2026 Andy Taylor. The changes
made in this fork: Copyright (C) 2026 their authors, as the Git history names them.

Violetbox is free software, licensed under the GNU General Public License,
version 2 or (at your option) any later version; see [LICENSE](LICENSE).

It does not include SGI's PROMs, IRIX or any other SGI software; users
supply their own. SGI, Indy, IRIX and related names are trademarks of their
respective owners. Violetbox is an independent project, not affiliated
with or endorsed by them.
