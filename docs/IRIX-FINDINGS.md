# IRIX on Violetbox: recommendations, faults and oddities

Found while testing Violetbox (December 2026 and January 2027) with IRIX 5.3 and 6.5.22 on the Indy, Indigo2 and Onyx, and with 4.0.5F and 5.3 on the R3000 Indigo.
These are things that look like emulator faults but, as far as we can tell, come from SGI's software.

**How sure is this?** Nothing here was checked on a real SGI machine. Each entry therefore says what it rests on:

- **Traced**: the cause was followed in SGI's program code.
- **Compared**: another library version, IRIX version or unrelated graphics board gives a telling result, but the faulty code was not found.
- **Observed**: the software sends the board something wrong, or nothing. The reason is not known.

"Traced" means in the programs as IRIX installs them, not in SGI's source code.

## Which IRIX for which machine

These recommendations are for Violetbox and rest on fresh installations.
**In short: take IRIX 6.5.22 unless you need 5.3** for old software or the look of its time. 6.5.22 is the last release for all these machines but the R3000 Indigo, and its OpenGL and IRIS GL pictures were right on nearly every point we tested (the exceptions are listed below), and so was everything we tested in its X server. 5.3 starts in about half the time.

| Machine | Graphics | Recommended | If it has to be 5.3 |
|---|---|---|---|
| Indigo (R3000) | Elan | 5.3, its last release | Works well; only dashed lines with an offset are wrong |
| Indigo (R3000) | Entry (LG1) | 5.3, its last release | Works well. Entry has 8 planes for colours: see the limits below |
| Indy | XL8 | 6.5.22 | Works well, without patch 1826 |
| Indy, Indigo2 | XL24 | 6.5.22 | Textures have faults with and without patch 1826 (see below) |
| Indy, Indigo2 | XZ | 6.5.22 | Works well, best with patch 1826; only dashed lines with an offset are wrong |
| Indigo2 | Elan, Extreme | 6.5.22 | As XZ, best with patch 1826 too |
| Indigo2 IMPACT (R4400) | Solid | 6.5.22 | Only with patch 1332. Without it there are no textures, and some programs that load one crash the kernel |
| Indigo2 IMPACT (R4400) | High, High AA | 6.5.22 | Works well, with the IMPACT edition of 5.3 |
| Indigo2 IMPACT (R4400) | Maximum, 1 MB | 6.5.22 | Works well, with the IMPACT edition of 5.3 |
| Indigo2 IMPACT (R4400) | Maximum, 4 MB | 6.5.22 | Works well, with the IMPACT edition of 5.3 |
| Indigo2 (R10000) | all IMPACT boards | 6.5.22 | Not possible: the R10000 needs IRIX 6.2 or later |
| Onyx (R4400) | RealityEngine2 | 6.5.22 | Works well, also with SGI's patch set of September 1997. Sound needs SGI's driver from a separate CD |
| Onyx (R10000) | RealityEngine2 | 6.5.22 | Not possible, as above |

**IRIX 4.0.5F** is the other choice for the Indigo, and the system of its time. IRIS GL works well in it, but it has no OpenGL, and programs made for IRIX 5 do not run.

"Works well" leaves aside the general limits of 5.3 and the few faults of its X server listed below.

### Before installing

- **Install with the graphics board you want to use.** IRIX installs the driver of that board only; with another one the screen stays black.
- **IMPACT with 5.3** needs SGI's own edition of 5.3 for the Indigo2 IMPACT, and a PROM of version 5.3.
- **Onyx:** a disk made with the R4400 does not start with the R10000, nor the other way round.

What SGI's patches solve is listed in [IRIX-PATCHES.md](IRIX-PATCHES.md).

### After installing IRIX 6.5.22

Nothing has to be patched for correct pictures. These eight patches are worth having on a machine that is really used. They installed without errors, and a load test of seven minutes passed on an Indigo2 R10000 and an Indigo2 Extreme. We have not tried them on the other machines.

| Patch | Brings |
|---|---|
| 5910 | Kernel fixes: crashes, hangs, a security hole |
| 5630 | Fixes for the XFS file system |
| 5738 | Network fixes, mostly against attacks |
| 5739, 5743, 5601 | NFS fixes |
| 5922 | Fixes for the threads library; needs 5910 |
| 7204 | US daylight-saving rules of 2007 |

- **Quake:** start it with `-nosubtex` on IMPACT boards. No patch for this is known to us; the fault is still in 6.5.30.
- **IMPACT:** set `SOFT_AA_POLYS` in the environment if a program should draw smooth polygon edges.

### After installing IRIX 5.3

- **Patch 1826** (OpenGL for XL, XZ, Elan and Extreme). According to SGI's release notes it fixes many real faults: programs that hang or crash, blending done before the depth test, wrong depths of lines, texts in the wrong colour. It also brings texture extensions.
  - **XL24:** a choice. With the patch `GL_RGB8` textures work, but in our tests other textures were lost and six of 41 Viewperf scenes came out wrong. Without it all those scenes are right. If a program misbehaves with one library, try the other.
  - **XZ, Elan, Extreme:** install it. Everything we test in OpenGL and IRIS GL was right on all three, nothing got worse, and changing parts of a texture (an extension) is new.
  - **XL8:** better not. It brings the same faults as on the XL24: other textures were lost, and the same six Viewperf scenes come out black or incomplete. Without it they are right.
- **Patch 1332** (Indigo2 IMPACT only). According to SGI's release notes it fixes about 50 faults, among them crashes and lost or damaged textures. It also replaces the kernel's graphics driver and the microcode of the board. With IMPACT Video, SGI also asks for patch 1271 or a later X server patch.
  - **Solid:** install it. Only with the patch does the board draw textures in 5.3; all our texture tests were right. The two things it breaks on High and Maximum (next point) do not work here either.
  - **High and Maximum:** a choice. It repairs the popup planes and lets the board do feedback, but it breaks two things that work without it: copying depth and stencil in OpenGL, and curves in IRIS GL unless the program switches culling off (see the tables below). Install it if a program crashes or loses textures.
- **Year 2000 files (`irix-5.3_y2kpatches`):** do not copy them over 5.3 *with XFS*. They are made for 5.3 without XFS, and their `libc` lacks functions such as `fseek64`.
- **If the installer hangs in "exit-commands"** after the big patch collection (seen on the Indy and the Onyx): restart, reload the installer and discard the saved exit-commands.
- **Network address:** change it in `/etc/hosts` and restart, not with `ifconfig` alone. If the network card has another address than the host's name, the file manager reports "Can't contact object server (10)" and the desktop has no icons.
- **Shared folder:** install `nfs3.sw.nfs3` and mount with `mount -t nfs3`.
- **Onyx, sound:** install the package `aso_audio` of the CD "Audio/Serial Option"; the [README of Violetbox](../README.md#the-onyx) says where to get it. Patch 1342 is not needed for it.

## Which OpenGL library is meant

On IRIX 5.3, several entries for the XL8 and XL24 depend on the edition of one file: SGI's OpenGL library for the XL boards (Newport),
`/usr/gfx/arch/IP22NG1/libGLcore.so`. Programs reach it through the link `/usr/lib/libGLcore.so`.

| Name here | Comes from | Size |
|---|---|---|
| **original library** | the IRIX 5.3 installation itself (package `eoe1.sw.gfx_lib`) | 1,494,964 bytes |
| **patch 1826 library** | SGI's patch `patchSG0001826`, which replaces that file | 1,652,736 bytes |

There is also an edition from patch 450 (1,559,096 bytes); we have not tested it.

## Crashes and hangs

| What happens | Where | Evidence |
|---|---|---|
| Loading a texture (`glTexImage2D`) after selection, evaluators and logic operations crashes the **kernel**. It looks up a table of texture memory, but this board has none, and none was set up | 5.3 without patch 1332, Solid IMPACT | Traced: kernel function `MgrasPlaceBaseAddr`, bad address 0xa8. Without the earlier calls it does not crash |
| Textures with the inner format `GL_RGB8` come out grey; larger ones crash the program. The old format `3` works | 5.3 with the original library, XL24 | Compared: the patch 1826 library draws them correctly. The fault stays without our recompiler |
| With no permanent client, the X server resets itself after every program. After an OpenGL program, the next program's request then stays in a queue and the program waits for ever. Not seen on the desktop, which always has clients | 5.3, IMPACT | Traced: the driver leaves a timer marked as running that no longer runs |
| `/etc/init.d/xdm stop` kills itself before it stops the X server, because it looks for processes named "xdm" and has that name too | 5.3 | Observed |

## Wrong pictures in OpenGL

| What happens | Where | Evidence |
|---|---|---|
| Changing part of a texture (`glTexSubImage2DEXT`) can lose the change: when texture memory is tidied up, the library (`libGLcore.so` for IMPACT) puts back its outdated copy. This gives **Quake** wrong textures; `-nosubtex` avoids it | 6.5.22 and still 6.5.30, IMPACT | Traced |
| `glDisable` has no effect on two-dimensional evaluator maps (`GL_MAP2_...`); the library goes on reporting them as switched on | 5.3 and 6.5, XL8 and XL24 | Compared: works on the other boards |
| Byte textures loaded while texturing is off are lost, ABGR is taken for RGBA, and old formats stay in force | 5.3 with the patch 1826 library, XL8 and XL24 | Compared: the original library does not do this. In a scene we traced, both send the board the same drawing commands, but the patched one sends black for the textured surfaces |
| Six Viewperf scenes (aw3, aw8, drv3, drv4, pro7, pro8) come out black or incomplete | 5.3 with the patch 1826 library, XL8 and XL24 | Compared: right with the original library |
| Changed parts of a three-dimensional texture never reach the board | Onyx | Observed |
| `glCopyPixels` with `GL_DEPTH` or `GL_STENCIL` always fails with the error `GL_INVALID_OPERATION` | 5.3 with patch 1332, all IMPACT boards | Traced: the patched library (`/usr/gfx/arch/IP22GR4/libGLcore.so`) asks for two notes about the window that it never writes itself. With the notes set by hand it copies correctly, as the original library does |
| NURBS curves in IRIS GL (`bgncurve`, `nurbscurve`) do not appear when culling (`N_CULLING`) is on, although they lie inside the window; surfaces do appear | 5.3, all IMPACT boards. With patch 1332 always, because its `/usr/gfx/arch/IGLOO/libgl.so` switches culling on by default. **Remedy in a program:** `setnurbsproperty(N_CULLING, 0.0)` | Compared: right with 6.5 on the same boards, and with 5.3 on XL and XZ. The library gets the right window size and matrices |

So on the XL24, patch 1826 repairs one texture fault and brings others; on the XL8 we saw only the new faults.

## Wrong pictures in the X server

| What happens | Where | Evidence |
|---|---|---|
| Dashed lines with an offset start at the wrong place; without an offset they are right | 5.3, XZ, Elan, Extreme; 4.0.5F on the Indigo's Elan | Traced: the X server shifts the pattern the wrong way before it sends it to the board. 6.5 sends it correctly |
| Drawing with a plane mask changes wrong colours in 12-bit true-colour windows (as double-buffered programs use them) | 5.3, all IMPACT boards, with and without patch 1332 | Observed: the X server sends masks with stray bits that differ from one time to the next. 6.5 sends clean ones |
| Drawing with a plane mask changes green instead of red, and red instead of green, in 12-bit true-colour windows | 4.0.5F, Indigo with Elan | Compared: for the same mask the X server of 5.3 sends the board the two swapped, as the board's pixels are ordered, and that of 4.0.5F does not. We cannot rule out that the board's microcode in 4.0.5F swaps them itself |

## Limits, not faults

| What | Where |
|---|---|
| No textures at all: the library draws the surfaces plain. 6.5 computes them in software | 5.3 without patch 1332, Solid IMPACT |
| Textures get only 4 bits a colour unless the program names a format; not with 4 MB | 5.3 and 6.5, Maximum IMPACT with 1 MB |
| Logic operations on colours work only as a kind of blending | 5.3 (OpenGL 1.0) |
| Polygons are smoothed only with `SOFT_AA_POLYS` in the environment | IMPACT |
| Smooth lines have 1 or 2 bits a colour; in 5.3's OpenGL a thin one can vanish | XL8, Entry (LG1) |
| Programs change each other's colours: there are only 256, and `ep` takes even those of the desktop for itself | Entry (LG1) |
| The demo `newave` wants 890 colours and `flight` 24 planes, so they do not start; take `flight_8bit` | Entry (LG1) |
| The labels of the demo `ep` stay empty, on the Elan only after its window was made smaller | Indigo |
| Popup planes are read back 16 times too large | 5.3 without patch 1332, IMPACT |
| `GL_LINEAR_DETAIL_ALPHA` is refused, `GL_LINEAR_DETAIL_COLOR` acts like `GL_LINEAR_DETAIL` | 6.5, IMPACT |
