/* xtest: draws with plain X and compares every pixel, read back with XGetImage, with its own calculation. A line per test. Built with MIPSpro (build-x.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#define N 200
typedef unsigned long P;
static Display *dpy; static Window win; static GC gc; static Visual *visual; static int depth, good, bad; static P all; static const char *kind;
static P want[N][N], tile[64][64]; static int tw, th; static unsigned char bits[64][64];

static P color(int i) /* some pixel value, different for each i */
{
    static const P many[8] = {0x000000, 0xff0000, 0x00ff00, 0x0000ff, 0xffff00, 0x804020, 0x123456, 0xffffff};
    return depth == 24 ? many[i & 7] : (P)(i & 7) * (depth > 8 ? 0x111 : 0x21) & all;
}
static P op(int f, P s, P d, P mask)
{
    P r = f == GXcopy ? s : f == GXxor ? s ^ d : f == GXand ? s & d : f == GXor ? s | d : f == GXinvert ? ~d : f == GXcopyInverted ? ~s : f == GXclear ? 0 : d;
    return ((r & mask) | (d & ~mask)) & all;
}
static void put(int x, int y, int f, P s, P mask) { if (x >= 0 && y >= 0 && x < N && y < N) want[y][x] = op(f, s, want[y][x], mask); }
static int mod(int a, int b) { a %= b; return a < 0 ? a + b : a; }
/* a clean ground: four fields of one colour each */
static void ground(void)
{
    int i, x, y; XSetClipMask(dpy, gc, None); XSetFunction(dpy, gc, GXcopy); XSetPlaneMask(dpy, gc, AllPlanes); XSetFillStyle(dpy, gc, FillSolid);
    for (i = 0; i < 4; i++) { XSetForeground(dpy, gc, color(i + 1)); XFillRectangle(dpy, win, gc, (i & 1) * N / 2, (i >> 1) * N / 2, N / 2, N / 2); }
    for (y = 0; y < N; y++) for (x = 0; x < N; x++) want[y][x] = color((x >= N / 2) + (y >= N / 2) * 2 + 1);
}
static int maps; /* xtest GROUPS N: a map of the wrong pixels for the first N failures */
static void compare(const char *name)
{
    static int wrong[20][20];
    XImage *im; int x, y, n = 0, fx = 0, fy = 0; P got = 0;
    memset(wrong, 0, sizeof wrong); XSync(dpy, False); im = XGetImage(dpy, win, 0, 0, N, N, AllPlanes, ZPixmap);
    for (y = 0; y < N; y++) for (x = 0; x < N; x++) { P p = XGetPixel(im, x, y) & all; if (p != want[y][x]) { wrong[y / 10][x / 10]++; if (!n++) fx = x, fy = y, got = p; } }
    XDestroyImage(im); if (n) bad++; else good++;
    if (n) printf("BAD  %s %s: %d pixels, first at %d,%d: %lx, not %lx\n", kind, name, n, fx, fy, got, want[fy][fx]); else printf("ok   %s %s\n", kind, name);
    if (n && n <= 60 && maps > 0) { im = XGetImage(dpy, win, 0, 0, N, N, AllPlanes, ZPixmap); printf("     "); for (y = 0; y < N; y++) for (x = 0; x < N; x++) if ((XGetPixel(im, x, y) & all) != want[y][x]) printf("%d,%d:%lx/%lx ", x, y, XGetPixel(im, x, y) & all, want[y][x]); printf("\n"); XDestroyImage(im); }
    if (n && maps > 0) for (maps--, y = 0; y < 20; y++) { printf("     "); for (x = 0; x < 20; x++) putchar(!wrong[y][x] ? '.' : wrong[y][x] < 34 ? 'o' : wrong[y][x] < 100 ? 'O' : '#'); printf("\n"); }
    fflush(stdout);
}
static Pixmap make_tile(int w, int h, int colors)
{
    Pixmap p = XCreatePixmap(dpy, win, w, h, depth); GC g = XCreateGC(dpy, p, 0, 0); int x, y; tw = w; th = h;
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) { tile[y][x] = color(colors == 1 ? 5 : colors == 2 ? ((x ^ y) >> 1 & 1) * 3 + 2 : (x + y * 3 + (x >> 3) + (y >> 2)) % 8); XSetForeground(dpy, g, tile[y][x]); XDrawPoint(dpy, p, g, x, y); }
    XFreeGC(dpy, g); return p;
}
static Pixmap make_bits(int w, int h)
{
    Pixmap p = XCreatePixmap(dpy, win, w, h, 1); GC g = XCreateGC(dpy, p, 0, 0); int x, y; tw = w; th = h;
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) { bits[y][x] = (x * 5 + y * 3 + x * y) % 7 < 3; XSetForeground(dpy, g, bits[y][x]); XDrawPoint(dpy, p, g, x, y); }
    XFreeGC(dpy, g); return p;
}
static void tiles(void)
{
    static const int size[][2] = {{8, 8}, {16, 16}, {32, 32}, {64, 64}, {4, 4}, {5, 7}, {40, 30}, {1, 16}, {16, 1}, {33, 9}, {64, 3}};
    static const int f[] = {GXcopy, GXxor, GXand, GXor, GXcopyInverted}; static const char *const fn[] = {"copy", "xor", "and", "or", "copy inverted"};
    int s, c, k, x, y; char name[100];
    for (c = 1; c <= 8; c = c == 1 ? 2 : c == 2 ? 8 : 9) for (s = 0; s < 11; s++) {
        Pixmap p = make_tile(size[s][0], size[s][1], c); ground();
        XSetTile(dpy, gc, p); XSetFillStyle(dpy, gc, FillTiled); XSetTSOrigin(dpy, gc, 3, 5); XFillRectangle(dpy, win, gc, 11, 13, 150, 140);
        for (y = 13; y < 153; y++) for (x = 11; x < 161; x++) put(x, y, GXcopy, tile[mod(y - 5, th)][mod(x - 3, tw)], ~0UL);
        sprintf(name, "tile %d x %d, colours: %d", tw, th, c); compare(name); XFreePixmap(dpy, p);
    }
    for (k = 1; k < 5; k++) for (s = 0; s < 6; s += 5) {
        Pixmap p = make_tile(size[s][0], size[s][1], 8); ground();
        XSetTile(dpy, gc, p); XSetFillStyle(dpy, gc, FillTiled); XSetTSOrigin(dpy, gc, 0, 0); XSetFunction(dpy, gc, f[k]); XFillRectangle(dpy, win, gc, 20, 30, 150, 140);
        for (y = 30; y < 170; y++) for (x = 20; x < 170; x++) put(x, y, f[k], tile[mod(y, th)][mod(x, tw)], ~0UL);
        sprintf(name, "tile %d x %d, %s", tw, th, fn[k]); compare(name); XFreePixmap(dpy, p);
    }
    { Pixmap p = make_tile(16, 16, 8); P m = depth == 24 ? 0x00fff0 : 0x5; ground(); XSetTile(dpy, gc, p); XSetFillStyle(dpy, gc, FillTiled); XSetTSOrigin(dpy, gc, 0, 0); XSetPlaneMask(dpy, gc, m);
      XFillRectangle(dpy, win, gc, 20, 30, 150, 140); for (y = 30; y < 170; y++) for (x = 20; x < 170; x++) put(x, y, GXcopy, tile[mod(y, th)][mod(x, tw)], m); compare("tile with plane mask"); XFreePixmap(dpy, p); }
    { Pixmap p = make_tile(16, 16, 8); XPoint t[3]; int n; ground(); /* the window's own ground */ XSetWindowBackgroundPixmap(dpy, win, p); XClearArea(dpy, win, 7, 9, 100, 111, False);
      for (y = 9; y < 120; y++) for (x = 7; x < 107; x++) put(x, y, GXcopy, tile[mod(y, th)][mod(x, tw)], ~0UL); compare("window ground of a tile"); XSetWindowBackground(dpy, win, 0); XFreePixmap(dpy, p); (void)t; (void)n; }
    { Pixmap p = make_tile(8, 8, 8); XRectangle r[40]; int i; ground(); XSetTile(dpy, gc, p); XSetFillStyle(dpy, gc, FillTiled); XSetTSOrigin(dpy, gc, 1, 2);
      for (i = 0; i < 40; i++) { r[i].x = i * 5; r[i].y = i * 37 % 170; r[i].width = 1 + i % 9; r[i].height = 1 + i * 7 % 23; }
      XFillRectangles(dpy, win, gc, r, 40); for (i = 0; i < 40; i++) for (y = 0; y < r[i].height; y++) for (x = 0; x < r[i].width; x++) put(r[i].x + x, r[i].y + y, GXcopy, tile[mod(r[i].y + y - 2, th)][mod(r[i].x + x - 1, tw)], ~0UL);
      compare("many small tiled boxes"); XFreePixmap(dpy, p); }
}
static void stipples(void)
{
    static const int size[][2] = {{8, 8}, {16, 16}, {32, 32}, {5, 7}, {40, 30}, {64, 64}, {33, 9}}; int s, o, x, y; char name[100];
    for (o = 0; o < 2; o++) for (s = 0; s < 7; s++) {
        Pixmap p = make_bits(size[s][0], size[s][1]); ground(); XSetStipple(dpy, gc, p); XSetFillStyle(dpy, gc, o ? FillOpaqueStippled : FillStippled); XSetTSOrigin(dpy, gc, 3, 5);
        XSetForeground(dpy, gc, color(7)); XSetBackground(dpy, gc, color(5)); XFillRectangle(dpy, win, gc, 11, 13, 150, 140);
        for (y = 13; y < 153; y++) for (x = 11; x < 161; x++) { int b = bits[mod(y - 5, th)][mod(x - 3, tw)]; if (b || o) put(x, y, GXcopy, color(b ? 7 : 5), ~0UL); }
        sprintf(name, "%spattern %d x %d", o ? "opaque " : "", tw, th); compare(name); XFreePixmap(dpy, p);
    }
}
static void solids(void)
{
    static const int f[] = {GXcopy, GXxor, GXand, GXor, GXinvert, GXcopyInverted, GXclear}; static const char *const fn[] = {"copy", "xor", "and", "or", "invert", "copy inverted", "clear"};
    int k, m, x, y; char name[100];
    for (k = 0; k < 7; k++) for (m = 0; m < 2; m++) {
        P mask = m ? (depth == 24 ? 0x0ff0f0UL : 0x6UL) : ~0UL; ground(); XSetForeground(dpy, gc, color(6)); XSetFunction(dpy, gc, f[k]); XSetPlaneMask(dpy, gc, mask); XFillRectangle(dpy, win, gc, 21, 33, 120, 111);
        for (y = 33; y < 144; y++) for (x = 21; x < 141; x++) put(x, y, f[k], color(6), mask); sprintf(name, "box, %s%s", fn[k], m ? ", plane mask" : ""); compare(name);
    }
    { XRectangle r[3]; int i; r[0].x = 10; r[0].y = 10; r[0].width = 50; r[0].height = 60; r[1].x = 90; r[1].y = 40; r[1].width = 33; r[1].height = 90; r[2].x = 20; r[2].y = 150; r[2].width = 170; r[2].height = 11;
      ground(); XSetClipRectangles(dpy, gc, 0, 0, r, 3, Unsorted); XSetForeground(dpy, gc, color(7)); XFillRectangle(dpy, win, gc, 5, 5, 180, 180);
      for (i = 0; i < 3; i++) for (y = r[i].y; y < r[i].y + r[i].height; y++) for (x = r[i].x; x < r[i].x + r[i].width; x++) if (x >= 5 && x < 185 && y < 185) put(x, y, GXcopy, color(7), ~0UL); compare("box clipped by three"); }
    { Pixmap p = make_bits(64, 64); ground(); XSetClipMask(dpy, gc, p); XSetClipOrigin(dpy, gc, 30, 40); XSetForeground(dpy, gc, color(7)); XFillRectangle(dpy, win, gc, 0, 0, N, N);
      for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) if (bits[y][x]) put(30 + x, 40 + y, GXcopy, color(7), ~0UL); compare("box through a mask"); XSetClipMask(dpy, gc, None); XFreePixmap(dpy, p); }
    ground(); XSetForeground(dpy, gc, color(7)); for (x = 3; x < N; x += 7) { XDrawLine(dpy, win, gc, x, 0, x, N - 1); for (y = 0; y < N; y++) put(x, y, GXcopy, color(7), ~0UL); }
    for (y = 2; y < N; y += 9) { XDrawLine(dpy, win, gc, 10, y, 180, y); for (x = 10; x <= 180; x++) put(x, y, GXcopy, color(7), ~0UL); } compare("straight lines");
    ground(); XSetForeground(dpy, gc, color(6)); for (x = 0; x < 500; x++) { XDrawPoint(dpy, win, gc, x * 7 % N, x * 13 % N); put(x * 7 % N, x * 13 % N, GXcopy, color(6), ~0UL); } compare("points");
}
static P before[N][N];
static void copies(void)
{
    static const int c[][4] = {{10, 10, 17, 12}, {40, 40, 30, 35}, {20, 60, 20, 61}, {60, 20, 57, 20}, {90, 90, 0, 0}, {5, 90, 95, 4}}; int i, x, y; char name[100]; XImage *im; char *d;
    for (i = 0; i < 6; i++) {
        Pixmap p = make_tile(32, 32, 8); ground(); XSetTile(dpy, gc, p); XSetTSOrigin(dpy, gc, 0, 0); for (y = 0; y < N; y++) for (x = 0; x < N; x++) want[y][x] = color((x / 3 + y / 5 * 3) & 7);
        d = (char *)malloc(N * N * 4); im = XCreateImage(dpy, visual, depth, ZPixmap, 0, d, N, N, depth == 24 ? 32 : 8, 0); if (!im) { printf("no image\n"); return; }
        if (depth > 8 && depth < 24) { XDestroyImage(im); d = (char *)malloc(N * N * 4); im = XCreateImage(dpy, visual, depth, ZPixmap, 0, d, N, N, 16, 0); }
        for (y = 0; y < N; y++) for (x = 0; x < N; x++) XPutPixel(im, x, y, want[y][x]); XPutImage(dpy, win, gc, im, 0, 0, 0, 0, N, N); XDestroyImage(im); if (!i) compare("image");
        XCopyArea(dpy, win, win, gc, c[i][0], c[i][1], 100, 90, c[i][2], c[i][3]); memcpy(before, want, sizeof want); for (y = 0; y < 90; y++) for (x = 0; x < 100; x++) put(c[i][2] + x, c[i][3] + y, GXcopy, before[c[i][1] + y][c[i][0] + x], ~0UL);
        sprintf(name, "copy %d,%d to %d,%d", c[i][0], c[i][1], c[i][2], c[i][3]); compare(name);
        if (!i) { XSetFunction(dpy, gc, GXxor); XCopyArea(dpy, win, win, gc, 0, 0, 50, 50, 100, 100); for (y = 0; y < 50; y++) for (x = 0; x < 50; x++) put(100 + x, 100 + y, GXxor, want[y][x], ~0UL); compare("copy, xor"); }
        if (!i) { P m = depth == 24 ? 0x0ff0f0UL : 0x6UL; memcpy(before, want, sizeof want); XSetFunction(dpy, gc, GXcopy); XSetPlaneMask(dpy, gc, m); XCopyArea(dpy, win, win, gc, 0, 0, 60, 50, 110, 20); XSetPlaneMask(dpy, gc, AllPlanes); for (y = 0; y < 50; y++) for (x = 0; x < 60; x++) put(110 + x, 20 + y, GXcopy, before[y][x], m); compare("copy, plane mask"); }
        XFreePixmap(dpy, p);
    }
    { Pixmap p = make_tile(64, 64, 8); ground(); XCopyArea(dpy, p, win, gc, 3, 4, 50, 40, 70, 71); for (y = 0; y < 40; y++) for (x = 0; x < 50; x++) put(70 + x, 71 + y, GXcopy, tile[y + 4][x + 3], ~0UL); compare("copy from a pixmap"); XFreePixmap(dpy, p); }
    { Pixmap p = make_bits(64, 64); ground(); XSetForeground(dpy, gc, color(7)); XSetBackground(dpy, gc, color(5)); XCopyPlane(dpy, p, win, gc, 1, 2, 60, 50, 33, 44, 1); for (y = 0; y < 50; y++) for (x = 0; x < 60; x++) put(33 + x, 44 + y, GXcopy, color(bits[y + 2][x + 1] ? 7 : 5), ~0UL); compare("copy of one plane"); XFreePixmap(dpy, p); }
}
/* What cannot be calculated here simply: the X server's own drawing into a pixmap, in software, is the measure. */
static void draw(int what, Drawable d, Font *fonts)
{
    static XPoint star[] = {{100, 10}, {150, 180}, {15, 70}, {185, 75}, {45, 185}}; static const char dash[] = {7, 3, 2, 4}; XSegment s[60]; XArc a[12]; XTextItem t[2]; int i;
    const char *const text = "The quick brown fox, 0123456789 [jumps]";
    for (i = 0; i < 60; i++) { s[i].x1 = i * 3; s[i].y1 = i * 31 % 190; s[i].x2 = i * 47 % 199; s[i].y2 = 195 - i * 2; }
    for (i = 0; i < 12; i++) { a[i].x = i * 14; a[i].y = i * 53 % 140; a[i].width = 5 + i * 4; a[i].height = 6 + i * 5 % 37; a[i].angle1 = i > 5 ? i * 1500 : 0; a[i].angle2 = i > 5 ? 9000 : 360 * 64; }
    XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter); XSetFillStyle(dpy, gc, FillSolid); XSetFunction(dpy, gc, GXcopy); XSetForeground(dpy, gc, color(7)); XSetBackground(dpy, gc, color(5));
    switch (what) {
        case 0: case 1: case 2: XSetFont(dpy, gc, fonts[what]); for (i = 0; i < 9; i++) XDrawString(dpy, d, gc, i * 7 - 9, 18 + i * 21, text, 39); break;
        case 3: case 4: case 5: XSetFont(dpy, gc, fonts[what - 3]); for (i = 0; i < 9; i++) XDrawImageString(dpy, d, gc, i * 7 - 9, 18 + i * 21, text, 39 - i * 4); break;
        case 6: XSetFont(dpy, gc, fonts[0]); XSetFunction(dpy, gc, GXxor); for (i = 0; i < 9; i++) XDrawString(dpy, d, gc, i * 7, 18 + i * 21, text, 39); break;
        case 7: t[0].chars = (char *)text; t[0].nchars = 10; t[0].delta = 3; t[0].font = fonts[1]; t[1].chars = (char *)text + 9; t[1].nchars = 9; t[1].delta = 6; t[1].font = fonts[2]; XDrawText(dpy, d, gc, 10, 60, t, 2); break;
        case 8: XFillPolygon(dpy, d, gc, star, 5, Complex, CoordModeOrigin); break;
        case 9: XFillArcs(dpy, d, gc, a, 12); break;
        case 10: XDrawArcs(dpy, d, gc, a, 6); break;
        case 11: XDrawArcs(dpy, d, gc, a, 12); break;
        case 12: XDrawSegments(dpy, d, gc, s, 60); break;
        case 13: XDrawLines(dpy, d, gc, star, 5, CoordModeOrigin); break;
        case 14: XSetLineAttributes(dpy, gc, 0, LineOnOffDash, CapButt, JoinMiter); XSetDashes(dpy, gc, 1, dash, 4); XDrawSegments(dpy, d, gc, s, 20); break;
        case 15: XSetLineAttributes(dpy, gc, 0, LineDoubleDash, CapButt, JoinMiter); XSetDashes(dpy, gc, 1, dash, 4); XDrawSegments(dpy, d, gc, s, 20); break;
        case 16: XSetLineAttributes(dpy, gc, 9, LineSolid, CapRound, JoinRound); XDrawLines(dpy, d, gc, star, 5, CoordModeOrigin); break;
        case 17: XSetLineAttributes(dpy, gc, 4, LineOnOffDash, CapButt, JoinMiter); XSetDashes(dpy, gc, 0, dash, 4); XDrawSegments(dpy, d, gc, s, 20); break;
        case 19: XSetFont(dpy, gc, fonts[3]); for (i = 0; i < 12; i++) XDrawImageString(dpy, d, gc, 5 + i, 18 + i * 15, text, 1 + i); break;
        case 20: XSetFont(dpy, gc, fonts[0]); for (i = 0; i < 9; i++) XDrawImageString(dpy, d, gc, 5 + i, 18 + i * 20, text, 1 + i); break;
        case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 28: { static const int to[8][2] = {{40, 20}, {40, -20}, {-40, 20}, {-40, -20}, {20, 40}, {20, -40}, {-20, 40}, {-20, -40}}; for (i = 0; i < 3; i++) XDrawLine(dpy, d, gc, 80 + i * 20, 90 + i, 80 + i * 20 + to[what - 21][0], 90 + i + to[what - 21][1]); break; }
        case 29: XSetLineAttributes(dpy, gc, 0, LineOnOffDash, CapButt, JoinMiter); XSetDashes(dpy, gc, 0, dash, 4); XDrawSegments(dpy, d, gc, s, 20); break;
        case 18: for (i = 0; i < 15; i++) XDrawRectangle(dpy, d, gc, 3 + i * 6, 5 + i * 5, 190 - i * 12, 180 - i * 9); break;
    }
    XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
}
static void shapes(void)
{
    static const char *const names[] = {"text, fixed font", "text, wide font", "text, small font", "text with ground, fixed font", "text with ground, wide font", "text with ground, small font", "text, xor", "text of two fonts", "star, filled",
        "arcs, filled", "ellipses", "arcs", "slanted lines", "joined lines", "dashed lines", "double dashed lines", "wide round lines", "wide dashed lines", "frames", "text with ground, 6x13, 1 to 12 long", "text with ground, fixed font, 1 to 9 long", "line 40 20", "line 40 -20", "line -40 20", "line -40 -20", "line 20 40", "line 20 -40", "line -20 40", "line -20 -40", "dashed lines, no offset"};
    Font f[4]; int i, x, y; XImage *im; Pixmap p = XCreatePixmap(dpy, win, N, N, depth);
    f[0] = XLoadFont(dpy, "fixed"); f[1] = XLoadFont(dpy, "-*-helvetica-bold-r-*-*-*-180-*-*-*-*-iso8859-1"); f[2] = XLoadFont(dpy, "-*-times-medium-r-*-*-*-100-*-*-*-*-iso8859-1");
    f[3] = XLoadFont(dpy, "6x13");
    for (i = 0; i < 30; i++) {
        ground(); for (x = 0; x < 4; x++) { XSetForeground(dpy, gc, color(x + 1)); XFillRectangle(dpy, p, gc, (x & 1) * N / 2, (x >> 1) * N / 2, N / 2, N / 2); }
        draw(i, p, f); im = XGetImage(dpy, p, 0, 0, N, N, AllPlanes, ZPixmap); for (y = 0; y < N; y++) for (x = 0; x < N; x++) want[y][x] = XGetPixel(im, x, y) & all; XDestroyImage(im);
        draw(i, win, f); compare(names[i]);
    }
    XFreePixmap(dpy, p);
}
static int run(int cls, int d, const char *name, const char *groups)
{
    XVisualInfo v; XSetWindowAttributes w; XEvent e;
    if (!XMatchVisualInfo(dpy, DefaultScreen(dpy), d, cls, &v)) { printf("no visual: %s\n", name); return 0; }
    visual = v.visual; depth = d; all = (1UL << d) - 1; kind = name;
    w.colormap = XCreateColormap(dpy, DefaultRootWindow(dpy), visual, AllocNone); w.border_pixel = 0; w.background_pixel = 0; w.override_redirect = True; w.event_mask = ExposureMask;
    win = XCreateWindow(dpy, DefaultRootWindow(dpy), 101, 103, N, N, 0, d, InputOutput, visual, CWBorderPixel | CWBackPixel | CWColormap | CWOverrideRedirect | CWEventMask, &w);
    XMapWindow(dpy, win); do XNextEvent(dpy, &e); while (e.type != Expose); gc = XCreateGC(dpy, win, 0, 0); XSetGraphicsExposures(dpy, gc, False);
    for (; *groups; groups++) switch (*groups) { case 't': tiles(); break; case 'p': stipples(); break; case 'b': solids(); break; case 'c': copies(); break; case 's': shapes(); break; }
    XDestroyWindow(dpy, win); return 1;
}
int main(int argc, char **argv)
{
    const char *g = argc > 1 ? argv[1] : "btpcs"; if (argc > 2) maps = atoi(argv[2]); dpy = XOpenDisplay(0); if (!dpy) { printf("no display\n"); return 1; }
    printf("X test, default depth %d\n", DefaultDepth(dpy, DefaultScreen(dpy)));
    run(PseudoColor, 8, "8 bit", g); run(PseudoColor, 12, "12 bit", g); run(TrueColor, 24, "24 bit", g); run(TrueColor, 8, "8 bit true", g); run(TrueColor, 12, "12 bit true", g);
    printf("%d good, %d bad\n", good, bad); return bad != 0;
}
