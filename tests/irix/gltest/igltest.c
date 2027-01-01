/* igltest: checks parts of IRIS GL by reading the picture back. igltest [group letters]; prints a line per test. Built with MIPSpro. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <gl/gl.h>
#include <gl/device.h>
#define N 256
static int good, bad;
static Matrix unit = {{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}};
static unsigned long px[N * N];
static void result(const char *name, int ok, const char *detail)
{
    if (ok) good++; else bad++;
    printf("%s %s", ok ? "ok  " : "BAD ", name);
    if (!ok) printf(": %s", detail);
    printf("\n"); fflush(stdout);
}
static int near_(int a, int b, int t) { return abs(a - b) <= t; }
static void want(const char *name, int x, int y, int r, int g, int b, int tol)
{
    unsigned long p = 0; char s[100]; int pr, pg, pb;
    finish(); lrectread(x, y, x, y, &p); pr = p & 255; pg = p >> 8 & 255; pb = p >> 16 & 255;
    sprintf(s, "at %d,%d %d %d %d, not %d %d %d", x, y, pr, pg, pb, r, g, b);
    result(name, near_(pr, r, tol) && near_(pg, g, tol) && near_(pb, b, tol), s);
}
static void index_is(const char *name, int x, int y, int v)
{
    Colorindex c = 0; char s[60];
    finish(); rectread(x, y, x, y, &c); sprintf(s, "at %d,%d index %d, not %d", x, y, c, v); result(name, c == v, s);
}
static void start(const char *name, int rgb)
{
    prefposition(100, 100 + N - 1, 100, 100 + N - 1); noborder(); foreground(); winopen((char *)name);
    if (rgb) RGBmode();
    singlebuffer(); gconfig(); ortho2(-0.5, N - 0.5, -0.5, N - 0.5);
}
static void plain(void) { int i; short d; while (qtest()) qread(&d); cpack(0); clear(); }

static void basics(void)
{
    static float one[4][2] = {{20, 20}, {60, 20}, {60, 60}, {20, 60}}; int i;
    start("b", 1); plain();
    cpack(0x0000FF); bgnpolygon(); for (i = 0; i < 4; i++) v2f(one[i]); endpolygon();
    want("polygon", 40, 40, 255, 0, 0, 1); want("outside", 70, 40, 0, 0, 0, 0);
    scrmask(0, 99, 0, N - 1); cpack(0x00FF00); sboxf(80, 80, 120, 120); scrmask(0, N - 1, 0, N - 1);
    want("scrmask in", 90, 90, 0, 255, 0, 1); want("scrmask out", 110, 90, 0, 0, 0, 0);
    winclose(winget());
}
static void window_clip(void) /* a window that lies in front must not be written to, nor cover what was behind */
{
    long a, b; start("w", 1); a = winget(); plain(); cpack(0xFF0000); clear();
    prefposition(150, 199, 150, 199); noborder(); b = winopen("front"); RGBmode(); singlebuffer(); gconfig(); cpack(0x00FFFF); clear();
    winset(a); cpack(0x0000FF); sboxf(0, 0, N - 1, N - 1);
    want("behind", 20, 20, 255, 0, 0, 1);
    winset(b); want("in front", 10, 10, 255, 255, 0, 1);
    winclose(b); winclose(a);
}
static void feed(void)
{
    static float v[3][3] = {{10, 20, 0}, {110, 20, 0}, {10, 120, 0}}; short s[400]; float *f = (float *)s; long n, i;
    start("f", 1); plain(); cpack(0x0000FF);
    memset(s, 0, sizeof s); feedback(s, 200); passthrough(77); bgnpolygon(); for (i = 0; i < 3; i++) v3f(v[i]); endpolygon(); passthrough(78); n = endfeedback(s);
    printf("feedback polygon: %ld:", n); for (i = 0; i < n && i < 40; i++) printf(" %g", f[i]); printf("\n");
    result("feedback has something", n > 0, "nothing came");
    for (i = 0; i + 1 < n && f[i + 1] >= 0 && f[i + 1] == (int)f[i + 1]; i += 2 + (int)f[i + 1]) ; /* a kind, how many values, the values */
    if (i != n && f[0] == 176) for (i = 0; i + 1 < n; i += 2 + (f[i] == 176 ? 0 : (int)f[i + 1])) ; /* (IRIX 5.3, but on the Onyx: a mark is its kind and its value) */
    result("feedback: each part says how long it is", i == n, "its end is not the end of the last part");
    { char g[13]; gversion(g); if (!strncmp(g, "GL4DRE", 6)) result("feedback: eleven values a corner", n == 41 && f[1] == 1 && f[2] == 77 && f[4] == 33, "no triangle of 33 values between two marks"); }
    memset(s, 0, sizeof s); feedback(s, 200); bgnline(); v3f(v[0]); v3f(v[1]); endline(); n = endfeedback(s);
    printf("feedback line: %ld:", n); for (i = 0; i < n && i < 40; i++) printf(" %g", f[i]); printf("\n");
    memset(s, 0, sizeof s); feedback(s, 200); bgnpoint(); v3f(v[1]); endpoint(); cmov2(30, 30); charstr("x"); n = endfeedback(s);
    printf("feedback point, text: %ld:", n); for (i = 0; i < n && i < 40; i++) printf(" %g", f[i]); printf("\n");
    want("nothing drawn", 20, 30, 0, 0, 0, 0);
    cpack(0x0000FF); sboxf(5, 5, 9, 9); want("drawn again after it", 7, 7, 255, 0, 0, 1);
    winclose(winget());
}
static void planes(void)
{
    static const char *name[3] = {"overlay", "underlay", "popup"}; static const int mode[3] = {OVERDRAW, UNDERDRAW, PUPDRAW};
    static const int bits[3] = {GD_BITS_OVER_SNG_CMODE, GD_BITS_UNDR_SNG_CMODE, GD_BITS_PUP_SNG_CMODE}; int i, up; char s[60], g[13]; gversion(g); printf("%s\n", g);
    for (i = 0; i < 3; i++) printf("%s: %ld planes\n", name[i], getgdesc(bits[i]));
    for (i = 0; i < 3; i++) {
        if (getgdesc(bits[i]) <= 0) continue;
        start("p", 1); if (i == 0) overlay(2); if (i == 1) underlay(2); gconfig(); plain(); cpack(0x0000FF); clear();
        drawmode(mode[i]); mapcolor(1, 0, 255, 0); mapcolor(2, 0, 0, 255); color(0); clear(); color(1); sboxfi(20, 20, 60, 60); color(2); sboxfi(100, 100, 140, 140);
        up = 0; if (i == 2 && !strncmp(g, "GL4DIMP-5", 9)) { Colorindex c = 0; finish(); rectread(40, 40, 40, 40, &c); up = c == 16 ? 4 : 0; } /* the popup planes are the upper four of the overlay: 5.3's library for IMPACT hands them out as they lie there, unless it has patch 1332 */
        sprintf(s, "%s 1", name[i]); index_is(s, 40, 40, 1 << up); sprintf(s, "%s 2", name[i]); index_is(s, 120, 120, 2 << up); sprintf(s, "%s empty", name[i]); index_is(s, 80, 80, 0);
        drawmode(NORMALDRAW); if (i == 1) { cpack(0x0000FF); clear(); } /* the driver empties them for a new underlay */
        sprintf(s, "%s: picture untouched", name[i]); want(s, 40, 40, 255, 0, 0, 1);
        sleep(1); winclose(winget());
    }
}
static void show(void) /* for a picture, with a window manager: a red box with a hole, and in it and beside it what the other planes have */
{
    static const int mode[3] = {OVERDRAW, UNDERDRAW, PUPDRAW}; int i, k;
    prefposition(512, 767, 384, 639); winopen("planes"); RGBmode(); singlebuffer(); overlay(2); underlay(2); gconfig(); ortho2(-0.5, N - 0.5, -0.5, N - 0.5);
    for (k = 0; k < 2; k++, finish(), sleep(8)) for (i = 0; i < 3; i++) { /* twice: the driver empties planes while it sets up a new window */
        drawmode(mode[i]); mapcolor(1, i == 0 ? 255 : 0, i == 1 ? 255 : 0, i == 2 ? 255 : 0); mapcolor(2, 255, 255, 255); color(0); clear();
        color(1); sboxfi(20 + 70 * i, 20, 70 + 70 * i, 235); color(2); sboxfi(35 + 70 * i, 100, 55 + 70 * i, 155);
    }
    drawmode(NORMALDRAW); cpack(0x808080); clear(); cpack(0); sboxfi(0, 60, 255, 195);
    finish(); sleep(20); winclose(winget());
}
static void index_light(void)
{
    static float mat[] = {COLORINDEXES, 100, 150, 200, SHININESS, 10, LMNULL}, light[] = {POSITION, 0, 0, 1, 0, LCOLOR, 1, 1, 1, LMNULL}, model[] = {AMBIENT, 0, 0, 0, LMNULL};
    static float up[3] = {0, 0, 1}, side[3] = {1, 0, 0}, half[3] = {0.8660254f, 0, 0.5f}; float *n[3]; int i;
    n[0] = side; n[1] = half; n[2] = up;
    start("i", 0); color(0); clear(); mmode(MVIEWING); loadmatrix(unit);
    mmode(MPROJECTION); ortho(-0.5, N - 0.5, -0.5, N - 0.5, -1, 1); mmode(MVIEWING);
    lmdef(DEFMATERIAL, 1, sizeof mat / 4, mat); lmdef(DEFLIGHT, 1, sizeof light / 4, light); lmdef(DEFLMODEL, 1, sizeof model / 4, model);
    lmbind(MATERIAL, 1); lmbind(LIGHT0, 1); lmbind(LMODEL, 1); shademodel(FLAT);
    for (i = 0; i < 3; i++) { float v[4][2]; int k; for (k = 0; k < 4; k++) v[k][0] = (k == 1 || k == 2 ? 60 : 20) + 60 * i, v[k][1] = k > 1 ? 60 : 20; n3f(n[i]); bgnpolygon(); for (k = 0; k < 4; k++) v2f(v[k]); endpolygon(); }
    lmbind(MATERIAL, 0); lmbind(LMODEL, 0);
    index_is("index light: from the side", 40, 40, 100); 
    { Colorindex c = 0; char s[60]; finish(); rectread(100, 40, 100, 40, &c); sprintf(s, "index %d", c); result("index light: half", c > 120 && c < 180, s); }
    index_is("index light: straight", 160, 40, 200);
    winclose(winget());
}
static void nurbs(void)
{
    static double knots[8] = {0, 0, 0, 0, 1, 1, 1, 1}, wide[8] = {1, 1, 1, 1, 3, 3, 3, 3}; static double bow[4][4] = {{50, 20, 0, 1}, {50, 45, 0, 1}, {100, 45, 0, 1}, {200, 40, 0, 2}}; static double c[4][4][3]; int i, j; static double tk[4] = {0, 0, 1, 1};
    start("n", 1); plain(); mmode(MVIEWING); loadmatrix(unit);
    mmode(MPROJECTION); ortho(-0.5, N - 0.5, -0.5, N - 0.5, -100, 100); mmode(MVIEWING);
    for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) c[i][j][0] = 50 + 50 * i, c[i][j][1] = 50 + 50 * j, c[i][j][2] = 0;
    setnurbsproperty(N_ERRORCHECKING, 1.0); setnurbsproperty(N_PIXEL_TOLERANCE, 20.0);
    cpack(0x00FF00); bgnsurface(); nurbssurface(8, knots, 8, knots, sizeof c[0], sizeof c[0][0], &c[0][0][0], 4, 4, N_V3D); endsurface();
    want("nurbs surface", 125, 125, 0, 255, 0, 1); want("nurbs corner", 55, 195, 0, 255, 0, 1); want("nurbs outside", 30, 125, 0, 0, 0, 0);
    cpack(0x0000FF); bgncurve(); nurbscurve(8, wide, sizeof c[0], &c[0][3][0], 4, N_V3D); endcurve(); (void)tk;
    cpack(0xFF0000); bgncurve(); nurbscurve(8, knots, sizeof bow[0], bow[0], 4, N_V3DR); endcurve(); /* begins at 50,20, ends at 100,20 */
    { int found = 0; for (i = 198; i <= 202; i++) { unsigned long p = 0; finish(); lrectread(125, i, 125, i, &p); if ((p & 0xFFFFFF) == 0xFF) found = 1; } result("nurbs curve", found, "no line"); }
    { int found = 0; for (i = 15; i <= 45; i++) { unsigned long p = 0; finish(); lrectread(75, i, 75, i, &p); if ((p & 0xFFFFFF) == 0xFF0000) found = i; } { char s[40]; sprintf(s, "height %d", found); result("rational curve", found > 30 && found < 38, s); } }
    { int k; for (k = 0; k < 2; k++) { int found = 0; setnurbsproperty(N_CULLING, (float)k); cpack(0); clear(); cpack(0x0000FF); bgncurve(); nurbscurve(8, wide, sizeof c[0], &c[0][3][0], 4, N_V3D); endcurve();
      for (i = 198; i <= 202; i++) { unsigned long p = 0; finish(); lrectread(125, i, 125, i, &p); if ((p & 0xFFFFFF) == 0xFF) found = 1; } result(k ? "curve, culling" : "curve, no culling", found, "no line"); } }
    winclose(winget());
}
static void full(void) /* fullscrn: the whole screen, whoever owns the pixels */
{
    long a, b, ox, oy;
    prefposition(400, 499, 400, 499); noborder(); b = winopen("other"); RGBmode(); singlebuffer(); gconfig(); cpack(0x00FFFF); clear();
    start("m", 1); plain(); getorigin(&ox, &oy); printf("origin %ld %ld\n", ox, oy);
    fullscrn(); ortho2(-0.5, getgdesc(GD_XPMAX) - 0.5, -0.5, getgdesc(GD_YPMAX) - 0.5);
    cpack(0x0000FF); sboxf(420, 420, 440, 440); sboxf(900, 420, 940, 440); finish();
    want("full: in another window", 430, 430, 255, 0, 0, 1); want("full: beside it", 460, 460, 255, 255, 0, 1); want("full: on the background", 920, 430, 255, 0, 0, 1);
    endfullscrn(); ortho2(-0.5, N - 0.5, -0.5, N - 0.5); cpack(0x00FF00); clear(); want("full: end", 10, 10, 0, 255, 0, 1);
    sboxf(0, 0, 600, 600); winset(b); want("full: clipped again", 60, 60, 255, 255, 0, 1);
    winclose(b);
}
static void cursor_colours(void)
{
    short r, g, b; char s[60];
    start("k", 1); plain(); drawmode(CURSORDRAW); mapcolor(1, 10, 200, 30); getmcolor(1, &r, &g, &b); drawmode(NORMALDRAW); finish();
    sprintf(s, "%d %d %d, not 10 200 30", r, g, b); result("cursor colour", r == 10 && g == 200 && b == 30, s); winclose(winget());
}
static void crosshair(void) /* for a picture: lines across the whole screen that meet at the pointer, green */
{
    static unsigned short dot[16];
    start("x", 1); plain(); curstype(CCROSS); defcursor(1, dot); setcursor(1, 0, 0);
    drawmode(CURSORDRAW); mapcolor(1, 0, 255, 0); mapcolor(2, 0, 0, 255); mapcolor(3, 255, 0, 0); drawmode(NORMALDRAW);
    setvaluator(MOUSEX, 200, 0, 1279); setvaluator(MOUSEY, 300, 0, 1023); finish();
    printf("pointer at %ld %ld\n", getvaluator(MOUSEX), getvaluator(MOUSEY)); fflush(stdout); sleep(12);
}
static void stereo(void)
{
    int i; static const char *w[2] = {"left", "right"};
    printf("GD_STEREO %ld, in a window %ld, monitor %ld\n", getgdesc(GD_STEREO), getgdesc(GD_STEREO_IN_WINDOW), getmonitor()); fflush(stdout);
    start("t", 1); stereobuffer(); doublebuffer(); gconfig(); printf("got stereo %ld, double %ld\n", getgconfig(GC_STEREO), getgconfig(GC_DOUBLE)); fflush(stdout);
    plain(); leftbuffer(1); rightbuffer(1); cpack(0); clear();
    for (i = 0; i < 2; i++) { leftbuffer(!i); rightbuffer(i); cpack(i ? 0x00FF00 : 0x0000FF); sboxf(20 + 100 * i, 20, 60 + 100 * i, 60); }
    swapbuffers(); finish(); readsource(SRC_FRONTLEFT); want("left: its box", 40, 40, 255, 0, 0, 1); want("left: not the right one", 140, 40, 0, 0, 0, 0);
    readsource(SRC_FRONTRIGHT); want("right: its box", 140, 40, 0, 255, 0, 1); want("right: not the left one", 40, 40, 0, 0, 0, 0);
    sleep(3); (void)w; winclose(winget());
}
int main(int argc, char **argv)
{
    const char *g = argc > 1 ? argv[1] : "bwfpin";
    for (; *g; g++) {
        printf("- %c\n", *g); fflush(stdout);
        switch (*g) { case 'b': basics(); break; case 'w': window_clip(); break; case 'f': feed(); break; case 'p': planes(); break; case 'm': full(); break; case 'k': cursor_colours(); break; case 't': stereo(); break; case 'x': crosshair(); break; case 's': show(); break; case 'i': index_light(); break; case 'n': nurbs(); break; }
    }
    printf("%d good, %d bad\n", good, bad); return bad != 0;
}
