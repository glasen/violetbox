# SGI's patches for IRIX 5.3 and 6.5.22

What the patches solve that matter for the Indy, Indigo2 and first Onyx.
This is a summary of SGI's release notes, which are inside every patch, and not a test: what we tried ourselves is in [IRIX-FINDINGS.md](IRIX-FINDINGS.md).
The patches are not part of Violetbox.

## IRIX 6.5.22

The [Internet Archive](https://archive.org/details/sgi-irix-patches) has 78 patches for 6.5.22; whoever put them there believes that these are all.
None of them repairs graphics on the machines that Violetbox emulates: the graphics patches are for Octane, Fuel, Tezro and Onyx4.
IRIX 6.5.23 and later cannot be installed on these machines.

### Worth having

| Patch | Area | Solves |
|---|---|---|
| 5910 | Kernel | Crashes (also "init died"), an XFS error, a damaged program file taking the system down, hanging programs with threads, a security hole. Replaces 5613 |
| 5630 | XFS | Two crashes, processes waiting forever for a lock, a hang with the NFS server |
| 5738 | Network | Several ways to attack ARP and TCP with forged packets |
| 5739 | NFS, autofs | About 25 faults: crashes, memory leaks, hangs, wrong rights, locks lost after the server restarts |
| 5743 | NFS tools | Old export entries left after a crash; locking without a user name (needs 5739) |
| 5601 | NFS mounts | Outdated export lists, access wrongly refused through symbolic links, a security hole |
| 5922 | Threads library | Threads that never wake up. Needs 5910 |
| 7204 | C library | US daylight saving of 2007, a crash when `TZ` is not set |

### For particular uses

| Patch | Area | Solves |
|---|---|---|
| 5731 | Fortran runtime, BLAS | Many faults, among them **wrong results** from the BLAS library on R5000 and R10000 |
| 5474 | Security | Holes in `gr_osview`, the desktop's icon library and temporary files |
| 5609 | Security | A local user can become root through `cpr` |
| 5386, 5533 | Security | Holes in CDE's help library and in SSL |
| 5734 | Images | Security holes in zlib and libpng, faults with TIFF files |
| 5856 | Sound files | MPEG audio: wrong conversion of the rate, unreadable files, slow playing |
| 7005 | C++ runtime | Hangs with exceptions and threads, faults with streams |
| 5577 | OpenMP | Crashes, wrong handling of threads |
| 5785 | PDF, printing | Large PDF files crash `xpdf` and the X server |
| 5806, 5807 | Login | Passwords with PAM; `xlock` refusing a second attempt |
| 7162, 5525, 5678 | Small ones | `xterm` closing on Ctrl-E, missing FTP log entries, damaged files on DVD-RAM |

## IRIX 5.3

SGI's CD "IRIX 5.3 Current Patches" of December 1997 has 207 patches and recommends a set for each machine: 44 for the Indy and Indigo2 (48 for 5.3 with XFS), 21 for the Onyx (27).
SGI advises installing a set as a whole. We read the notes of about 20 patches, of the others only the titles.

| Patch | For | Solves |
|---|---|---|
| 2185, 2068 | Kernel: Indy and Indigo2; Onyx | Many crashes and deadlocks, wrong clocks, unreliable starting of programs, detours around processor faults |
| 951 | IRIS GL on XL | A crash with the 250 MHz Indigo2, wrong lighting, shading and textures |
| 225, 1149 | XS to Extreme | Wrong textured polygons; stencil and depth buffer in each other's way |
| 1826 | OpenGL, all but IMPACT | Hangs, crashes, wrong depth, wrong order of blending. It also **brings faults on the XL boards**, see [IRIX-FINDINGS.md](IRIX-FINDINGS.md) |
| 1332, 1798 | IMPACT: graphics, X server | Lost or bad textures, timeouts, crashes. 1332 also breaks two things, see [IRIX-FINDINGS.md](IRIX-FINDINGS.md) |
| 568, 918, 1103 | RealityEngine | "Bad CP Command" and timeouts, OpenGL faults, an exception in `glXMakeCurrent` |
| 1799 | X server, all but IMPACT | Crashes, very high memory use, wrong display of windows |
| 1407, 1342 | Sound: Indy and Indigo2; Onyx | Swapped channels with four of them. 1407 also a hang of the Indy after pressing the volume buttons; 1342 has the Onyx's sound driver |
| 1477 | NFS | Lost data, crashes of the server, wrong locks |
| 2098, 2292 | Network | (only the titles read) |
| 2224, 1580 | SCSI: 5.3; 5.3 with XFS | (only the titles read) |
| 2216, 2228, 2286 and others | Security | Holes in `login`, `eject`, the C library and more |

### Faults real machines had too

The kernel's notes describe these. With unpatched 5.3 they need not be a fault of the emulator:

- The R4600SC with 133 MHz loses about 30 seconds a day.
- R4600: a certain load or store at the end of a page causes a false crash (bug 316772).
- R5000: a false "TLB modified" exception with damaged address registers (bug 436779).
- R4000 and R4400: the processor can hang in the handler for TLB misses (bug 469770).
