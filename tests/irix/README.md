# Tests inside IRIX

Unlike the unit tests, these run in an installed IRIX on the emulated machines, through SGI's own
X server and libraries, and read the picture back. The results so far are in
[IRIX-FINDINGS.md](../../docs/IRIX-FINDINGS.md) as far as the faults are IRIX's.

| Program | Checks | Groups (letters) |
|---|---|---|
| `gltest/xtest.c` | the X server; every pixel against its own calculation | `btpcs` |
| `gltest/gltest.c` | OpenGL | `rdctsaxmE`, and `V` for all visuals |
| `gltest/igltest.c` | IRIS GL | `bwfpin`; `x`: a crosshair cursor for 12 seconds, to look at |
| `gltest/memfill.c` | memory: `memfill 3 280` fills 840 MB and reads it back (`cc -o32 -mips2`, for 5.3 and 6.5) | |
| Viewperf 6.1.1 (not included) | 41 scenes against pictures drawn by the PC | |

A line per check, `ok` or `BAD` with what was read and what was expected.

## What has to be there

Nothing of SGI's or SPEC's is in this repository. The scripts look beside the
repository's folder, whatever its own name is, for:

```
violetbox-run/roms/            SGI's PROMs (only used with ROMS=FOLDER)
violetbox-run/NAME/            installed disks for boards.py (its table B has the names)
add/                              SGI's CDs as folders, for fresh.py
specviewperf/                     Viewperf's archive and the program built from it
onyx/work/disk/                   the Onyx's disks and NVRAM: onyx65-gfx.img, onyx65-nvram.bin (6.5),
                                  onyx53-clean.img, onyx65-nvram-g.bin (5.3)
onyx/work/                        what the tests write
```

The scripts need Python 3 with Pillow (`compare.py` NumPy as well), the emulator in `build/`
(or `VIOLETBOX=`, for the Onyx's tests `VB_IP19=`), and some gigabytes of disk space for each machine, as they work on copies.

## Building the programs

With MIPSpro, in IRIX 6.5. The results stay out of the repository.

```
cc -o32 -mips2 -O -o xtest xtest.c -lX11
cc -n32 -mips3 -O -o gltest gltest.c -lGL -lXext -lX11 -lm
cc -n32 -mips3 -O -o igltest igltest.c -lgl -lX11 -lm
```

For IRIX 5.3 `gltest53` and `igltest53`, the same with `-o32 -mips2`. All go into `gltest/`.

## Running them

| Command | Does |
|---|---|
| `gltest/boards.py` | lists the Indy's and Indigo²'s boards; with names it tests them, 1 to 3 minutes each. `X=`, `GL=`, `IRIS=`: the groups; `VP=all`: Viewperf |
| `gltest/fresh.py 53\|65 MACHINE BOARD` | installs IRIX over the network on an empty disk; `boards.py fresh/53-indy-xz` then tests that |
| `gltest/run.sh gltest rdctsaxmE 200` | a program on the Onyx with 6.5, for so many seconds of machine time |
| `gltest/run53.sh gltest rdctsaxmE 200` | the same with 5.3 |
| `viewperf/scenes.py` | prepares Viewperf's scenes and the PC's pictures |
| `viewperf/onyx.sh NAME`, `onyx53.sh NAME` | draws the scenes on the Onyx |
| `viewperf/compare.py NAME` | compares them with the PC's |

The first comment of each script has its other options. More than one at a time works with different
`RUN=` and `PORT=` (`boards.py` needs neither).
