/* gltest: checks parts of OpenGL by reading the picture back. gltest [group letters]; prints a line per test. Built with MIPSpro. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <GL/gl.h>
#include <GL/glx.h>
#define N 256
#ifndef GL_TEXTURE_COLOR_TABLE_SGI /* (the headers of 5.3) */
#define GL_TEXTURE_COLOR_TABLE_SGI 0x80BC
#endif
#ifndef GLX_SAMPLE_BUFFERS_SGIS
#define GLX_SAMPLE_BUFFERS_SGIS 100000
#endif
static int impact; /* SGI's library sends no scale of depths and no shift of stencil values read */
static int gr2; /* XZ, Elan, Extreme: SGI's library takes stencil values from the wrong end of the word */
static int step[3], stencils; /* the difference between two shades in a window with less than 8 bits a colour; planes of stencil */
static int marks; /* group K: the number of the next test goes to the board as a point size, to find it in a trace */
static int good, bad, doubled, unscaled, late, old; /* old: IRIX 5.3, which lacks some functions */
static int plain; /* 5.3 on Solid IMPACT: its library draws no textures, and loading one can crash the kernel */
static Display *dpy; static Window win;
static unsigned char big[N * N * 16], in[N * N * 16];

static void result(const char *name, int ok, const char *detail)
{
    GLenum e = glGetError();
    if (e) ok = 0;
    if (ok) good++; else bad++;
    printf("%s %s", ok ? "ok  " : "BAD ", name);
    if (!ok) printf(": %s", detail);
    if (e) printf(" (GL error %x)", e);
    printf("\n"); fflush(stdout);
    if (marks) glPointSize(good + bad + 1), glPointSize(1);
}
static int near_(double a, double b, double t) { return fabs(a - b) <= t; }
/* the colour at a place, by the plainest read there is */
static void want(const char *name, int x, int y, int r, int g, int b, int tol)
{
    unsigned char p[4]; char s[100];
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    sprintf(s, "at %d,%d %d %d %d, not %d %d %d", x, y, p[0], p[1], p[2], r, g, b);
    result(name, near_(p[0], r, tol + step[0]) && near_(p[1], g, tol + step[1]) && near_(p[2], b, tol + step[2]), s);
}
static void clear(float r, float g, float b) { glClearColor(r, g, b, 1); glClearDepth(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT); }
static void box(int x, int y, int w, int h, float z)
{
    glBegin(GL_QUADS); glVertex3f(x, y, z); glVertex3f(x + w, y, z); glVertex3f(x + w, y + h, z); glVertex3f(x, y + h, z); glEnd();
}
static void four(void) /* red and green below, blue and white above; 100x100 at 20,20 */
{
    clear(0, 0, 0);
    glColor3f(1, 0, 0); box(20, 20, 50, 50, 0); glColor3f(0, 1, 0); box(70, 20, 50, 50, 0);
    glColor3f(0, 0, 1); box(20, 70, 50, 50, 0); glColor3f(1, 1, 1); box(70, 70, 50, 50, 0);
}
static double value(const void *p, GLenum type, int i)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return ((unsigned char *)p)[i] / 255.0;
    case GL_BYTE: return (2.0 * ((signed char *)p)[i] + 1) / 255.0;
    case GL_UNSIGNED_SHORT: return ((unsigned short *)p)[i] / 65535.0;
    case GL_SHORT: return (2.0 * ((short *)p)[i] + 1) / 65535.0;
    case GL_UNSIGNED_INT: return ((unsigned int *)p)[i] / 4294967295.0;
    case GL_INT: return (2.0 * ((int *)p)[i] + 1) / 4294967295.0;
    default: return ((float *)p)[i];
    }
}
static void put(void *p, GLenum type, int i, double v)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: ((unsigned char *)p)[i] = v * 255 + .5; break;
    case GL_BYTE: ((signed char *)p)[i] = floor((v * 255 - 1) / 2 + .5); break;
    case GL_UNSIGNED_SHORT: ((unsigned short *)p)[i] = v * 65535 + .5; break;
    case GL_SHORT: ((short *)p)[i] = floor((v * 65535 - 1) / 2 + .5); break;
    case GL_UNSIGNED_INT: ((unsigned int *)p)[i] = v * 4294967295.0; break;
    case GL_INT: ((int *)p)[i] = floor((v * 4294967295.0 - 1) / 2); break;
    default: ((float *)p)[i] = v;
    }
}
static struct { GLenum f; const char *name; int n; int c[4]; } formats[] = {
    {GL_RGBA, "RGBA", 4, {0, 1, 2, 3}}, {GL_RGB, "RGB", 3, {0, 1, 2}}, {GL_RED, "RED", 1, {0}}, {GL_GREEN, "GREEN", 1, {1}}, {GL_BLUE, "BLUE", 1, {2}},
    {GL_ALPHA, "ALPHA", 1, {3}}, {GL_LUMINANCE, "LUMINANCE", 1, {4}}, {GL_LUMINANCE_ALPHA, "LUMINANCE_ALPHA", 2, {4, 3}}, {GL_ABGR_EXT, "ABGR", 4, {3, 2, 1, 0}}};
static struct { GLenum t; const char *name; int size; } types[] = {{GL_UNSIGNED_BYTE, "ubyte", 1}, {GL_BYTE, "byte", 1}, {GL_UNSIGNED_SHORT, "ushort", 2},
    {GL_SHORT, "short", 2}, {GL_UNSIGNED_INT, "uint", 4}, {GL_INT, "int", 4}, {GL_FLOAT, "float", 4}};

static void reads(void)
{
    int f, t, i; char name[100], s[200];
    clear(0.2, 0.4, 0.6); want("read clear colour", 100, 100, 51, 102, 153, 1);
    four();
    want("read red", 30, 30, 255, 0, 0, 0); want("read green", 80, 30, 0, 255, 0, 0); want("read blue", 30, 80, 0, 0, 255, 0); want("read white", 80, 80, 255, 255, 255, 0);
    for (f = 0; f < 9; f++) for (t = 0; t < 7; t++) {
        /* a box of 4x4 over the middle: rows are 2 of one, 2 of the other */
        static const double colors[4][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 1}};
        int x, y, ok = 1, n = formats[f].n; memset(big, 0x55, 1000);
        glReadPixels(68, 68, 4, 4, formats[f].f, types[t].t, big);
        s[0] = 0;
        for (y = 0; y < 4; y++) for (x = 0; x < 4; x++) for (i = 0; i < n; i++) {
            const double *c = colors[(y > 1) * 2 + (x > 1)]; int k = formats[f].c[i];
            double w = k == 4 ? c[0] + c[1] + c[2] : c[k], g; if (w > 1) w = 1;
            g = value((char *)big + y * 4 * n * types[t].size, types[t].t, x * n + i);
            if (!near_(g, w, .01)) { if (ok) sprintf(s, "pixel %d,%d part %d is %g, not %g", x, y, i, g, w); ok = 0; }
        }
        sprintf(name, "read %s %s", formats[f].name, types[t].name); result(name, ok, s);
    }
    for (f = 0; f < 2; f++) { /* large: goes another way */
        int n = formats[f].n, wrong = 0, x, y;
        glPixelStorei(GL_PACK_ALIGNMENT, 1); memset(big, 0x55, N * N * 4);
        glReadPixels(0, 0, 201, 200, formats[f].f, GL_UNSIGNED_BYTE, big);
        for (y = 0; y < 200; y++) for (x = 0; x < 201; x++) {
            int in_ = x >= 20 && x < 120 && y >= 20 && y < 120, r = x >= 70, u = y >= 70; unsigned char *p = big + (y * 201 + x) * n;
            if (p[0] != (in_ && r == u ? 255 : 0) || p[1] != (in_ && r ? 255 : 0) || p[2] != (in_ && u ? 255 : 0)) { if (!wrong) sprintf(s, "first at %d,%d: %d %d %d", x, y, p[0], p[1], p[2]); wrong++; }
        }
        sprintf(name, "read large %s", formats[f].name); result(name, !wrong, s);
    }
    glPixelStorei(GL_PACK_ROW_LENGTH, 10); glPixelStorei(GL_PACK_SKIP_ROWS, 1); glPixelStorei(GL_PACK_SKIP_PIXELS, 2); memset(big, 0x55, 1000);
    glReadPixels(68, 68, 4, 4, GL_RGB, GL_UNSIGNED_BYTE, big);
    sprintf(s, "%x %x %x %x", big[30], big[36], big[37], big[48]);
    result("read with row length and skips", big[30] == 0x55 && big[36] == 255 && big[37] == 0 && big[48] == 0x55, s);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0); glPixelStorei(GL_PACK_SKIP_ROWS, 0); glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    { float z[4]; unsigned char st[4];
      glEnable(GL_DEPTH_TEST); clear(0, 0, 0); box(20, 20, 50, 50, -0.5);
      glReadPixels(68, 30, 4, 1, GL_DEPTH_COMPONENT, GL_FLOAT, z); sprintf(s, "%g %g", z[0], z[3]);
      result("read depth", near_(z[0], .75, .001) && near_(z[3], 1, .001), s);
      glDisable(GL_DEPTH_TEST);
      glEnable(GL_STENCIL_TEST); glStencilFunc(GL_ALWAYS, 5, 255); glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE); box(20, 20, 50, 50, 0); glDisable(GL_STENCIL_TEST);
      glReadPixels(68, 30, 4, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, st); sprintf(s, "%d %d", st[0], st[3]);
      if (stencils && !gr2) result("read stencil", st[0] == 5 && st[3] == 0, s); }
    if (doubled) { glDrawBuffer(GL_FRONT); clear(1, 0, 0); glDrawBuffer(GL_BACK); clear(0, 1, 0); glReadBuffer(GL_FRONT); want("read front buffer", 9, 9, 255, 0, 0, 0);
        glReadBuffer(GL_BACK); want("read back buffer", 9, 9, 0, 255, 0, 0); }
}
static void draws(void)
{
    int f, t, i, x, y; char name[100];
    for (f = 0; f < 9; f++) for (t = 0; t < 7; t++) {
        static const double c[5] = {.8, .4, .2, 1, .6}; int n = formats[f].n, r, g, b, k;
        for (i = 0; i < 64; i++) for (k = 0; k < n; k++) put(in, types[t].t, i * n + k, c[formats[f].c[k]]);
        clear(0, 0, 0); glRasterPos2i(40, 40); glDrawPixels(8, 8, formats[f].f, types[t].t, in);
        r = g = b = 0;
        for (k = 0; k < n; k++) { int j = formats[f].c[k]; if (j == 0) r = 204; if (j == 1) g = 102; if (j == 2) b = 51; if (j == 4) r = g = b = 153; }
        sprintf(name, "draw %s %s", formats[f].name, types[t].name); want(name, 47, 47, r, g, b, 2);
    }
    clear(0, 0, 0); for (y = 0; y < 100; y++) for (x = 0; x < 101; x++) { unsigned char *p = in + (y * 101 + x) * 3; p[0] = x * 2; p[1] = y * 2; p[2] = 7; }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glRasterPos2i(10, 20); glDrawPixels(101, 100, GL_RGB, GL_UNSIGNED_BYTE, in);
    want("draw large", 10, 20, 0, 0, 7, 0); want("draw large", 110, 119, 200, 198, 7, 0); want("draw large", 60, 40, 100, 40, 7, 0); want("draw large outside", 111, 60, 0, 0, 0, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 101); glPixelStorei(GL_UNPACK_SKIP_ROWS, 50); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 25);
    clear(0, 0, 0); glDrawPixels(10, 10, GL_RGB, GL_UNSIGNED_BYTE, in); want("draw with row length and skips", 13, 21, 56, 102, 7, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    for (i = 0; i < 4; i++) { static const unsigned char q[12] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255}; memcpy(in + i * 3, q + i * 3, 3); }
    clear(0, 0, 0); glPixelZoom(10, 5); glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, in);
    want("zoom", 19, 24, 255, 0, 0, 0); want("zoom", 20, 24, 0, 255, 0, 0); want("zoom", 12, 25, 0, 0, 255, 0); want("zoom", 29, 29, 255, 255, 255, 0); want("zoom outside", 30, 29, 0, 0, 0, 0);
    clear(0, 0, 0); glRasterPos2i(50, 50); glPixelZoom(-4, -4); glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, in); want("zoom negative", 49, 49, 255, 0, 0, 0); want("zoom negative", 43, 43, 255, 255, 255, 0);
    glPixelZoom(1, 1); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    memset(in, 100, 400); glRasterPos2i(40, 40);
    glPixelTransferf(GL_RED_SCALE, 2); glPixelTransferf(GL_GREEN_BIAS, .2); clear(0, 0, 0); glDrawPixels(8, 8, GL_RGBA, GL_UNSIGNED_BYTE, in);
    glPixelTransferf(GL_RED_SCALE, 1); glPixelTransferf(GL_GREEN_BIAS, 0); want("scale and bias", 44, 44, 200, 151, 100, 1);
    { float m[4]; m[0] = 1; m[1] = .5; m[2] = .25; m[3] = 0; glPixelMapfv(GL_PIXEL_MAP_R_TO_R, 4, m); glPixelTransferi(GL_MAP_COLOR, 1); clear(0, 0, 0); glDrawPixels(8, 8, GL_RGBA, GL_UNSIGNED_BYTE, in);
      glPixelTransferi(GL_MAP_COLOR, 0); want("pixel map", 44, 44, 128, 0, 0, 1); }
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); clear(1, 1, 1); for (i = 0; i < 64; i++) { in[i * 4] = 0; in[i * 4 + 1] = 0; in[i * 4 + 2] = 255; in[i * 4 + 3] = 128; }
    glDrawPixels(8, 8, GL_RGBA, GL_UNSIGNED_BYTE, in); want("draw blended", 44, 44, 127, 127, 255, 1); glDisable(GL_BLEND);
    { float z[64]; for (i = 0; i < 64; i++) z[i] = .25; clear(0, 0, 0); glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glColor3f(0, 0, 1); glDrawPixels(8, 8, GL_DEPTH_COMPONENT, GL_FLOAT, z);
      glDepthFunc(GL_LESS); glColor3f(1, 0, 0); box(30, 30, 30, 30, 0); want("draw depth hides", 42, 42, 0, 0, 255, 255); want("draw depth beside", 52, 52, 255, 0, 0, 0);
      { float d; glReadPixels(44, 44, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &d); sprintf(name, "%g", d); result("draw depth", near_(d, .25, .001), name); } glDisable(GL_DEPTH_TEST); }
    memset(in, 3, 64); clear(0, 0, 0); glDrawPixels(8, 8, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, in); glEnable(GL_STENCIL_TEST); glStencilFunc(GL_EQUAL, 3, 255); glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glColor3f(1, 1, 0); box(30, 30, 30, 30, 0); glDisable(GL_STENCIL_TEST); want("draw stencil", 44, 44, 255, 255, 0, 0); want("draw stencil beside", 52, 52, 0, 0, 0, 0);
    { static float m0[2] = {0, 1}, m1[2] = {1, 0}; memset(in, 0xAA, 64); clear(0, 0, 0); glPixelMapfv(GL_PIXEL_MAP_I_TO_R, 2, m0); glPixelMapfv(GL_PIXEL_MAP_I_TO_G, 2, m1); glPixelMapfv(GL_PIXEL_MAP_I_TO_B, 2, m0);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glDrawPixels(8, 8, GL_COLOR_INDEX, GL_BITMAP, in); glPixelStorei(GL_UNPACK_ALIGNMENT, 4); want("draw bits", 40, 44, 255, 0, 255, 0); want("draw bits", 41, 44, 0, 255, 0, 0); }
}
static void copies(void)
{
    four(); glRasterPos2i(140, 140); glCopyPixels(20, 20, 100, 100, GL_COLOR);
    want("copy", 150, 150, 255, 0, 0, 0); want("copy", 200, 150, 0, 255, 0, 0); want("copy", 150, 200, 0, 0, 255, 0); want("copy source", 30, 30, 255, 0, 0, 0);
    four(); glRasterPos2i(25, 25); glCopyPixels(20, 20, 100, 100, GL_COLOR); want("copy overlapping", 72, 72, 255, 0, 0, 0); want("copy overlapping", 77, 77, 255, 255, 255, 0);
    four(); glRasterPos2i(140, 10); glPixelZoom(.5, 2); glCopyPixels(20, 20, 100, 100, GL_COLOR); glPixelZoom(1, 1); want("copy zoomed", 160, 100, 255, 0, 0, 0); want("copy zoomed", 170, 115, 255, 255, 255, 0);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); clear(0, 0, 0); box(20, 20, 40, 40, -.5); glRasterPos2i(100, 100); glCopyPixels(20, 20, 40, 40, GL_DEPTH);
    { float d; char s[50]; glReadPixels(110, 110, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &d); sprintf(s, "%g", d); result("copy depth", near_(d, .75, .001), s); } glDepthFunc(GL_LESS); glDisable(GL_DEPTH_TEST);
    glEnable(GL_STENCIL_TEST); clear(0, 0, 0); glStencilFunc(GL_ALWAYS, 6, 255); glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE); box(20, 20, 40, 40, 0); glDisable(GL_STENCIL_TEST); glRasterPos2i(100, 100); glCopyPixels(20, 20, 40, 40, GL_STENCIL);
    { unsigned char d; char s[50]; glReadPixels(110, 110, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &d); sprintf(s, "%d", d); if (stencils && !gr2) result("copy stencil", d == 6, s); }
    /* scale and bias of depths, shift and offset of stencil values */
    { static float d[64]; static unsigned char v[64]; unsigned char b = 0; float r = 0; char t[50]; int x;
      glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); clear(0, 0, 0); for (x = 0; x < 64; x++) d[x] = .5, v[x] = 3;
      glPixelTransferf(GL_DEPTH_SCALE, .5); glPixelTransferf(GL_DEPTH_BIAS, .125);
      glRasterPos2i(40, 40); glDrawPixels(8, 8, GL_DEPTH_COMPONENT, GL_FLOAT, d); box(100, 100, 140, 140, -.5); /* .75 */
      glRasterPos2i(160, 160); glCopyPixels(100, 100, 20, 20, GL_DEPTH);
      glReadPixels(110, 110, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &r); sprintf(t, "%g", r); result("read depth with scale", near_(r, unscaled || impact ? .75 : .5, .001), t); /* (on the Onyx 5.3 tells the board only whole numbers: no scale) */
      glPixelTransferf(GL_DEPTH_SCALE, 1); glPixelTransferf(GL_DEPTH_BIAS, 0);
      glReadPixels(43, 43, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &r); sprintf(t, "%g", r); result("draw depth with scale", near_(r, unscaled ? .5 : .375, .001), t);
      glReadPixels(165, 165, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &r); sprintf(t, "%g", r); result("copy depth with scale", near_(r, unscaled ? .75 : .5, .001), t);
      glDepthFunc(GL_LESS); glDisable(GL_DEPTH_TEST);
      glClear(GL_STENCIL_BUFFER_BIT); glRasterPos2i(100, 100); glDrawPixels(8, 8, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, v);
      glPixelTransferi(GL_INDEX_SHIFT, 1); glPixelTransferi(GL_INDEX_OFFSET, 1);
      glRasterPos2i(40, 40); glDrawPixels(8, 8, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, v); glRasterPos2i(160, 160); glCopyPixels(100, 100, 8, 8, GL_STENCIL);
      glReadPixels(103, 103, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &b); sprintf(t, "%d", b); if (stencils && !gr2) result("read stencil with shift", b == (impact ? 3 : 7), t);
      glPixelTransferi(GL_INDEX_SHIFT, 0); glPixelTransferi(GL_INDEX_OFFSET, 0);
      glReadPixels(43, 43, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &b); sprintf(t, "%d", b); if (stencils && !gr2) result("draw stencil with shift", b == 7, t);
      glReadPixels(163, 163, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &b); sprintf(t, "%d", b); if (stencils && !gr2) result("copy stencil with shift", b == 7, t); }
}
static int has(const char *name);
/* since OpenGL 1.1 colours have their own switch, before that it was a kind of blending */
static void logic(int on) { if (on) glEnable(0x0BF1), glEnable(0x0BF2); else glDisable(0x0BF1), glDisable(0x0BF2); glGetError(); if (old) { if (on) glEnable(GL_BLEND); else glDisable(GL_BLEND); glBlendEquationEXT(on ? GL_LOGIC_OP : GL_FUNC_ADD_EXT); } }
/* late: the patched library of IRIX 5.3 for the XL forgets a texture of bytes that was loaded before textures were switched on, unless something is drawn and the shading changes, and takes ABGR for RGBA */
static void texture_on(GLenum kind) { glEnable(kind); if (late) { glBegin(GL_POINTS); glVertex2i(1, 1); glEnd(); glShadeModel(GL_SMOOTH); } }
static void texquad(int size) { texture_on(GL_TEXTURE_2D); glColor3f(1, 1, 1); glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2i(20, 20); glTexCoord2f(1, 0); glVertex2i(20 + size, 20); glTexCoord2f(1, 1); glVertex2i(20 + size, 20 + size);
    glTexCoord2f(0, 1); glVertex2i(20, 20 + size); glEnd(); glDisable(GL_TEXTURE_2D); if (late) glShadeModel(GL_FLAT); }
static void textures(void)
{
    int f, t, i, k; char name[100];
    static const GLenum inside[] = {GL_ALPHA8_EXT, GL_LUMINANCE4_EXT, GL_LUMINANCE8_EXT, GL_LUMINANCE12_EXT, GL_LUMINANCE16_EXT, GL_LUMINANCE8_ALPHA8_EXT, GL_LUMINANCE12_ALPHA4_EXT, GL_LUMINANCE12_ALPHA12_EXT, GL_INTENSITY8_EXT,
        GL_RGB2_EXT, GL_RGB5_EXT, GL_RGB8_EXT, GL_RGB12_EXT, GL_RGBA4_EXT, GL_RGB5_A1_EXT, GL_RGBA8_EXT, GL_RGBA12_EXT};
    static const char *insides[] = {"ALPHA8", "LUMINANCE4", "LUMINANCE8", "LUMINANCE12", "LUMINANCE16", "LUMINANCE8_ALPHA8", "LUMINANCE12_ALPHA4", "LUMINANCE12_ALPHA12", "INTENSITY8", "RGB2", "RGB5", "RGB8", "RGB12", "RGBA4", "RGB5_A1", "RGBA8", "RGBA12"};
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    for (f = 0; f < 9; f++) for (t = 0; t < 7; t++) { /* sources */
        static const double c[5] = {.8, .4, .2, 1, .6}; int n = formats[f].n, r = 0, g = 0, b = 0;
        for (i = 0; i < 64; i++) for (k = 0; k < n; k++) put(in, types[t].t, i * n + k, i % 8 < 4 ? c[formats[f].c[k]] : 0);
        for (k = 0; k < n; k++) { int j = formats[f].c[k]; if (j == 0) r = 204; if (j == 1) g = 102; if (j == 2) b = 51; if (j == 4) r = g = b = 153; }
        if (late && formats[f].f == GL_ABGR_EXT) continue;
        glTexImage2D(GL_TEXTURE_2D, 0, 4, 8, 8, 0, formats[f].f, types[t].t, in); clear(0, 0, 1); texquad(64);
        sprintf(name, "texture from %s %s", formats[f].name, types[t].name); want(name, 40, 40, r, g, b, 2);
    }
    for (i = 0; i < 64; i++) { in[i * 4] = 204; in[i * 4 + 1] = 102; in[i * 4 + 2] = 51; in[i * 4 + 3] = 255; }
    for (f = 0; f < 17; f++) { /* forms in texture memory */
        int l = f < 9, tol = f == 9 ? 50 : f == 1 || f == 10 || f == 13 || f == 14 ? 9 : 2;
        if (old && impact && (f == 0 || f == 8)) continue; /* (5.3 has neither ALPHA8 nor INTENSITY8 there) */
        glTexImage2D(GL_TEXTURE_2D, 0, inside[f], 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); clear(0, 0, 1); texquad(64);
        sprintf(name, "texture as %s", insides[f]); /* (IRIX sends ALPHA8 like INTENSITY8, made from red: the Onyx cannot tell them apart; other boards leave the colour white) */ want(name, 40, 40, f ? 204 : 230, f ? l ? 204 : 102 : 230, f ? l ? 204 : 51 : 230, f ? tol : 28);
    }
    for (f = 1; f < 5; f++) { glTexImage2D(GL_TEXTURE_2D, 0, f, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); clear(0, 0, 1); texquad(64); sprintf(name, "texture as %d", f); want(name, 40, 40, 204, f < 3 ? 204 : 102, f < 3 ? 204 : 51, 2); }
    for (i = 0; i < 4096; i++) { in[i * 4] = 204; in[i * 4 + 1] = 102; in[i * 4 + 2] = 51; in[i * 4 + 3] = 255; } /* parts: only of 32 by 32, and in the texture's own format */
    if (has("GL_EXT_subtexture") || !old) { static unsigned char part[1024 * 4]; for (i = 0; i < 1024; i++) { part[i * 4] = i < 512 ? 255 : 0; part[i * 4 + 1] = (i & 31) < 16 ? 0 : 255; part[i * 4 + 2] = 0; part[i * 4 + 3] = 255; } /* (the manual: only in textures made without an image) */
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8_EXT, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0); for (i = 0; i < 4; i++) glTexSubImage2DEXT(GL_TEXTURE_2D, 0, (i & 1) * 32, (i >> 1) * 32, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, in); /* (IRIX: all parts of a texture have the same size) */ clear(0, 0, 1); texquad(64); want("whole texture in parts", 60, 60, 204, 102, 51, 2);
      glEnable(GL_TEXTURE_2D); glTexSubImage2DEXT(GL_TEXTURE_2D, 0, 32, 32, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, part); glDisable(GL_TEXTURE_2D); /* (the library sends parts only while textures are on) */ clear(0, 0, 1); texquad(64); want("part of a texture", 56, 56, 255, 0, 0, 0); want("part of a texture", 78, 56, 255, 255, 0, 0); want("part of a texture", 56, 78, 0, 0, 0, 0); want("part of a texture", 78, 78, 0, 255, 0, 0); want("beside the part", 40, 60, 204, 102, 51, 2); }
    if (!old) { four(); glCopyTexImage2DEXT(GL_TEXTURE_2D, 0, GL_RGB8_EXT, 38, 38, 64, 64, 0); clear(0, 0, 0); texquad(64); want("texture from the picture", 30, 30, 255, 0, 0, 0); want("texture from the picture", 76, 76, 255, 255, 255, 0); want("texture from the picture", 76, 30, 0, 255, 0, 0);
    four(); glCopyTexSubImage2DEXT(GL_TEXTURE_2D, 0, 32, 0, 22, 72, 32, 32); clear(0, 0, 0); texquad(64); want("part from the picture", 76, 30, 0, 0, 255, 0); }
    { unsigned char got[8 * 8 * 4]; char s[60]; for (i = 0; i < 64; i++) { in[i * 4] = 204; in[i * 4 + 1] = 102; in[i * 4 + 2] = 51; in[i * 4 + 3] = 255; } glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8_EXT, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); memset(got, 0, 256); if (late) texquad(8); glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got);
      sprintf(s, "%d %d %d %d", got[100], got[101], got[102], got[103]); result("get a texture back", near_(got[100], 204, 1) && near_(got[101], 102, 1) && near_(got[102], 51, 1) && got[103] == 255, s); }
    if (!old) { GLuint n[2]; unsigned char w[64 * 3]; glGenTexturesEXT(2, n); for (i = 0; i < 2; i++) { memset(w, i ? 255 : 128, sizeof w); glBindTextureEXT(GL_TEXTURE_2D, n[i]); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexImage2D(GL_TEXTURE_2D, 0, 3, 8, 8, 0, GL_RGB, GL_UNSIGNED_BYTE, w); }
      clear(0, 0, 0); glBindTextureEXT(GL_TEXTURE_2D, n[0]); texquad(20); glBindTextureEXT(GL_TEXTURE_2D, n[1]); glTranslatef(100, 0, 0); texquad(20); glTranslatef(-100, 0, 0); want("texture objects", 30, 30, 128, 128, 128, 1); want("texture objects", 130, 30, 255, 255, 255, 0); glBindTextureEXT(GL_TEXTURE_2D, 0); }
    { unsigned char line[24]; for (i = 0; i < 8; i++) { line[i * 3] = i * 36; line[i * 3 + 1] = 0; line[i * 3 + 2] = 255 - i * 36; } glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexImage1D(GL_TEXTURE_1D, 0, 3, 8, 0, GL_RGB, GL_UNSIGNED_BYTE, line); clear(0, 0, 0); texture_on(GL_TEXTURE_1D); glBegin(GL_QUADS); glTexCoord1f(0); glVertex2i(0, 0); glTexCoord1f(1); glVertex2i(80, 0); glVertex2i(80, 20); glTexCoord1f(0); glVertex2i(0, 20); glEnd(); glDisable(GL_TEXTURE_1D); glShadeModel(GL_FLAT);
      want("1D texture", 5, 10, 0, 0, 255, 0); want("1D texture", 55, 10, 180, 0, 75, 0); }
    if (strstr((char *)glGetString(GL_EXTENSIONS), "GL_EXT_texture3D")) { for (i = 0; i < 128; i++) { in[i * 4] = i < 64 ? 255 : 0; in[i * 4 + 1] = i < 64 ? 0 : 255; in[i * 4 + 2] = 0; in[i * 4 + 3] = 255; }
      glTexParameteri(GL_TEXTURE_3D_EXT, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_3D_EXT, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexImage3DEXT(GL_TEXTURE_3D_EXT, 0, GL_RGBA8_EXT, 8, 8, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, in);
      clear(0, 0, 0); glEnable(GL_TEXTURE_3D_EXT); glColor3f(1, 1, 1); glBegin(GL_QUADS); glTexCoord3f(0, 0, 0); glVertex2i(0, 0); glTexCoord3f(1, 0, 1); glVertex2i(80, 0); glTexCoord3f(1, 1, 1); glVertex2i(80, 80); glTexCoord3f(0, 1, 0); glVertex2i(0, 80); glEnd(); glDisable(GL_TEXTURE_3D_EXT);
      want("3D texture", 20, 20, 255, 0, 0, 0); want("3D texture", 60, 20, 0, 255, 0, 0);
      { static unsigned char v[8 * 16 * 32 * 4], part[32 * 4 * 2 * 4]; int x, y, z; unsigned char *q = v; /* (IMPACT: parts 32 or more wide) */
        for (z = 0; z < 8; z++) for (y = 0; y < 16; y++) for (x = 0; x < 32; x++) { *q++ = x * 8; *q++ = y * 16; *q++ = z * 32; *q++ = 255; } for (i = 0; i < 1024; i++) part[i] = 255;
        glTexImage3DEXT(GL_TEXTURE_3D_EXT, 0, GL_RGBA8_EXT, 32, 16, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, v); if (has("GL_EXT_subtexture")) /* (the Onyx has them only in two dimensions) */ glTexSubImage3DEXT(GL_TEXTURE_3D_EXT, 0, 0, 4, 2, 32, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, part);
        clear(0, 0, 0); glEnable(GL_TEXTURE_3D_EXT);
        for (i = 0; i < 8; i++) { float r = (i + .5) / 8; int at = i * 32; glBegin(GL_QUADS); glTexCoord3f(0, 0, r); glVertex2i(at, 0); glTexCoord3f(1, 0, r); glVertex2i(at + 32, 0); glTexCoord3f(1, 1, r); glVertex2i(at + 32, 64); glTexCoord3f(0, 1, r); glVertex2i(at, 64); glEnd(); }
        glDisable(GL_TEXTURE_3D_EXT);
        for (i = 0; i < 8; i++) { int at = i * 32; want("3D texture, layers", at + 3, 5, 24, 16, i * 32, 0); want("3D texture, layers", at + 29, 61, 232, 240, i * 32, 0);
          if (i == 1 || i == 4) want("3D texture, not replaced", at + 10, 20, 80, 80, i * 32, 0); if (has("GL_EXT_subtexture") && (i == 2 || i == 3 && !(old && impact))) /* (5.3 on the IMPACT takes the second layer from where a whole one would end) */ want("3D texture, part replaced", at + 10, 20, 255, 255, 255, 0); } } }
}
static void smooth(void)
{
    unsigned char p[3]; char s[80]; int i, sum = 0, between = 0, full = 0;
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glColor3f(1, 1, 1);
    clear(0, 0, 0); glEnable(GL_LINE_SMOOTH); glBegin(GL_LINES); glVertex2f(20, 20); glVertex2f(120, 50); glEnd(); glDisable(GL_LINE_SMOOTH);
    for (i = 30; i < 41; i++) { glReadPixels(70, i, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, p); sum += p[0]; between += p[0] > 5 && p[0] < 250; } sprintf(s, "sum %d, %d between", sum, between); result("smooth line", sum > 150 && sum < 420 && between >= 1, s);
    glDisable(GL_BLEND); clear(0, 0, 0); glLineWidth(4); glBegin(GL_LINES); glVertex2f(20, 60); glVertex2f(60, 60); glVertex2f(100, 20); glVertex2f(100, 60); glEnd(); glLineWidth(1);
    for (i = sum = 0; i < 20; i++) { glReadPixels(40, 50 + i, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, p); sum += p[0] > 250; } sprintf(s, "%d rows", sum); result("wide line, flat", sum == 4, s);
    for (i = sum = 0; i < 20; i++) { glReadPixels(90 + i, 40, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, p); sum += p[0] > 250; } sprintf(s, "%d columns", sum); result("wide line, upright", sum == 4, s);
    clear(0, 0, 0); glEnable(GL_LINE_STIPPLE); glLineStipple(2, 0x0C3F); glBegin(GL_LINES); glVertex2f(20, 60.5); glVertex2f(120, 60.5); glEnd(); /* 12 on, 8 off, 4 on, 8 off */
    want("dashed line, on", 31, 60, 255, 255, 255, 0); want("dashed line, off", 32, 60, 0, 0, 0, 0); want("dashed line, off", 39, 60, 0, 0, 0, 0); want("dashed line, on again", 40, 60, 255, 255, 255, 0); want("dashed line, off again", 44, 60, 0, 0, 0, 0); want("dashed line, repeated", 52, 60, 255, 255, 255, 0);
    clear(0, 0, 0); glBegin(GL_LINE_STRIP); glVertex2f(20, 60.5); glVertex2f(28, 60.5); glVertex2f(120, 60.5); glEnd(); glDisable(GL_LINE_STIPPLE); want("dashed strip, on", 31, 60, 255, 255, 255, 0); want("dashed strip, off", 33, 60, 0, 0, 0, 0); glEnable(GL_BLEND);
    clear(0, 0, 0); glEnable(GL_POINT_SMOOTH); glPointSize(9); glBegin(GL_POINTS); glVertex2f(60.5, 60.5); glEnd(); glDisable(GL_POINT_SMOOTH); glPointSize(1); want("smooth point, middle", 60, 60, 255, 255, 255, 0); want("smooth point, corner", 57, 57, 191, 191, 191, 40); want("smooth point, outside", 56, 56, 0, 0, 0, 5);
    glEnable(GL_POLYGON_SMOOTH); glBlendFunc(GL_SRC_ALPHA_SATURATE, GL_ONE); glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT); glBegin(GL_TRIANGLES); glVertex2f(20, 20); glVertex2f(120, 20); glVertex2f(20, 60); glEnd(); glDisable(GL_POLYGON_SMOOTH);
    between = 0; for (i = 30; i < 50; i++) { glReadPixels(70, i, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, p); between += p[0] > 5 && p[0] < 250; full += p[0] > 249; } sprintf(s, "%d between, %d full", between, full); glGetIntegerv(GL_ALPHA_BITS, &i); if (impact) puts("     (on IMPACT SGI's library smooths polygons only with SOFT_AA_POLYS in the environment)"); else if (i) result("smooth polygon", between >= 1 && between < 4 && full > 7 && full < 12, s);
    glDisable(GL_BLEND);
}
static void accum(void)
{
    int b; glGetIntegerv(GL_ACCUM_RED_BITS, &b); if (!b) return;
    glClearAccum(0, 0, 0, 0); glClear(GL_ACCUM_BUFFER_BIT); clear(.8, .4, 0); glAccum(GL_ACCUM, .5); clear(0, .4, .8); glAccum(GL_ACCUM, .5); clear(0, 0, 0); glAccum(GL_RETURN, 1); want("accumulate", 50, 50, 102, 102, 102, 2);
    glAccum(GL_MULT, .5); glAccum(GL_RETURN, 1); want("accumulate, multiply", 50, 50, 51, 51, 51, 2); glAccum(GL_ADD, .5); glAccum(GL_RETURN, 1); want("accumulate, add", 50, 50, 179, 179, 179, 3);
    clear(.2, .2, .2); glAccum(GL_LOAD, 2); glAccum(GL_RETURN, .5); want("accumulate, load", 50, 50, 51, 51, 51, 2);
    glClearAccum(1, 0, 0, 1); glClear(GL_ACCUM_BUFFER_BIT); glAccum(GL_RETURN, 1); want("clear accumulation", 50, 50, 255, 0, 0, 2);
}
static void modes(void)
{
    GLuint sel[64]; GLfloat fb[64]; int n; char s[100];
    for (n = 0; n < 4; n++) {
        static const char *const name[] = {"colour mask, red", "colour mask, green", "colour mask, blue", "colour mask, red and blue"}; int r = n == 0 || n == 3, g = n == 1, b = n >= 2;
        clear(0, 0, 1); glColorMask(r, g, b, 1); glColor3f(1, 1, 0); box(20, 20, 50, 50, 0); glClearColor(0, 1, 0, 1); glEnable(GL_SCISSOR_TEST); glScissor(100, 20, 50, 50); glClear(GL_COLOR_BUFFER_BIT); glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
        want(name[n], 45, 45, r * 255, g * 255, b ? 0 : 255, 0); sprintf(s, "%s, cleared", name[n]); want(s, 125, 45, 0, g * 255, b ? 0 : 255, 0);
    }
    glSelectBuffer(64, sel); glRenderMode(GL_SELECT); glInitNames(); glPushName(7); box(20, 20, 50, 50, 0); glLoadName(8); box(500, 500, 50, 50, 0); glLoadName(9); box(90, 20, 50, 50, 0); n = glRenderMode(GL_RENDER);
    sprintf(s, "%d hits, names %d %d", n, sel[3], sel[7]); result("selection", n == 2 && sel[0] == 1 && sel[3] == 7 && sel[7] == 9, s);
    sprintf(s, "%u %u, %u %u", sel[1], sel[2], sel[5], sel[6]); result("selection, depths", sel[1] == sel[2] && sel[1] > 0x7F000000u && sel[1] < 0x81000000u && sel[5] == sel[1], s);
    glSelectBuffer(64, sel); glRenderMode(GL_SELECT); glInitNames(); glPushName(1); glPushName(2); box(20, 20, 50, 50, -.5); glPopName(); box(20, 20, 50, 50, .5); glPopName(); n = glRenderMode(GL_RENDER);
    sprintf(s, "%d hits: %u names %u %u, %u names %u", n, sel[0], sel[3], sel[4], sel[5], sel[8]); result("selection, two names", n == 2 && sel[0] == 2 && sel[3] == 1 && sel[4] == 2 && sel[5] == 1 && sel[8] == 1 && sel[1] > sel[6], s);
    glFeedbackBuffer(64, GL_2D, fb); glRenderMode(GL_FEEDBACK); glBegin(GL_TRIANGLES); glVertex2f(20, 30); glVertex2f(50, 30); glVertex2f(20, 60); glEnd(); n = glRenderMode(GL_RENDER);
    sprintf(s, "%d values: %g %g %g %g", n, fb[0], fb[1], fb[2], fb[3]); result("feedback", n == 8 && fb[0] == GL_POLYGON_TOKEN && fb[1] == 3 && near_(fb[2] + fb[4] + fb[6], 90, .1) && near_(fb[3] + fb[5] + fb[7], 120, .1), s); /* (from any corner) */
    clear(0, 0, 0); { GLfloat c[2][4]; GLfloat pts[4][3]; GLfloat v[4]; int i; for (i = 0; i < 4; i++) { pts[i][0] = 20 + i * 20; pts[i][1] = 50; pts[i][2] = 0; } (void)c;
      glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 4, &pts[0][0]); glEnable(GL_MAP1_VERTEX_3); glColor3f(0, 1, 0); glLineWidth(3); glBegin(GL_LINE_STRIP); for (i = 0; i <= 10; i++) glEvalCoord1f(i / 10.0); glEnd(); glLineWidth(1); (void)v; want("evaluator", 50, 50, 0, 255, 0, 0); }
    clear(0, 0, 0); { static GLfloat p[2][3][3] = {{{10, 10, 0}, {10, 60, 0}, {10, 110, 0}}, {{210, 10, 0}, {210, 60, 0}, {210, 110, 0}}}, col[2][2][4] = {{{1, 0, 0, 1}, {0, 1, 0, 1}}, {{0, 0, 1, 1}, {1, 1, 1, 1}}}; /* u goes right, v up */
      glShadeModel(GL_SMOOTH); glMap2f(GL_MAP2_VERTEX_3, 0, 2, 9, 2, 0, 1, 3, 3, &p[0][0][0]); glMap2f(GL_MAP2_COLOR_4, 0, 2, 8, 2, 0, 1, 4, 2, &col[0][0][0]); glEnable(GL_MAP2_VERTEX_3); glEnable(GL_MAP2_COLOR_4);
      glMapGrid2f(8, 0, 2, 4, 0, 1); glEvalMesh2(GL_FILL, 0, 8, 0, 4); glDisable(GL_MAP2_VERTEX_3); glDisable(GL_MAP2_COLOR_4); glShadeModel(GL_FLAT);
      want("surface, lower left", 11, 11, 255, 0, 0, 7); want("surface, upper left", 11, 108, 0, 255, 0, 7); want("surface, lower right", 208, 11, 0, 0, 255, 7); want("surface, upper right", 208, 108, 255, 255, 255, 5);
      if (glIsEnabled(GL_MAP2_COLOR_4)) { static GLfloat white[4][4] = {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}; puts("     (glDisable has no effect on two-dimensional maps in SGI's library for the XL: white colours instead)"); glMap2f(GL_MAP2_COLOR_4, 0, 2, 8, 2, 0, 1, 4, 2, &white[0][0]); } }
    clear(0, 0, 1); logic(1); glLogicOp(GL_XOR); glColor3f(1, 1, 1); box(20, 20, 50, 50, 0); logic(0); want("logic xor", 30, 30, 255, 255, 0, 0);
    clear(0, 0, 1); box(20, 20, 50, 50, 0); logic(1); box(80, 20, 50, 50, 0); logic(0); want("logic, not on", 30, 30, 255, 255, 255, 0); want("logic, on again", 90, 30, 255, 255, 0, 0);
    if (has("GL_EXT_blend_logic_op")) { clear(0, 0, 1); glEnable(GL_BLEND); glBlendEquationEXT(GL_LOGIC_OP); box(20, 20, 50, 50, 0); glBlendEquationEXT(GL_FUNC_ADD_EXT); glDisable(GL_BLEND); want("logic as blending", 30, 30, 255, 255, 0, 0); }
    if (plain) return;
    { static GLfloat p[2][2][3] = {{{10, 10, 0}, {10, 110, 0}}, {{210, 10, 0}, {210, 110, 0}}}, t[2][2][2] = {{{0, 0}, {0, 1}}, {{1, 0}, {1, 1}}}, nn[2][3] = {{0, 0, 1}, {0, 0, 1}}, line[2][3] = {{20, 150, 0}, {120, 150, 0}}, shades[2][4] = {{1, 0, 0, 1}, {0, 0, 1, 1}}; int i; static unsigned char tx[12] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
      clear(0, 0, 0); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexImage2D(GL_TEXTURE_2D, 0, 3, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, tx); glPixelStorei(GL_UNPACK_ALIGNMENT, 4); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); texture_on(GL_TEXTURE_2D);
      glMap2f(GL_MAP2_VERTEX_3, 0, 1, 6, 2, 0, 1, 3, 2, &p[0][0][0]); glMap2f(GL_MAP2_TEXTURE_COORD_2, 0, 1, 4, 2, 0, 1, 2, 2, &t[0][0][0]); glEnable(GL_MAP2_VERTEX_3); glEnable(GL_MAP2_TEXTURE_COORD_2); glEnable(GL_AUTO_NORMAL);
      glBegin(GL_QUADS); glEvalCoord2f(0, 0); glEvalCoord2f(1, 0); glEvalCoord2f(1, 1); glEvalCoord2f(0, 1); glEnd(); glDisable(GL_AUTO_NORMAL); glDisable(GL_MAP2_TEXTURE_COORD_2); glDisable(GL_TEXTURE_2D); glShadeModel(GL_FLAT);
      want("surface with texture", 60, 30, 255, 0, 0, 0); want("surface with texture", 160, 30, 0, 255, 0, 0); want("surface with texture", 160, 90, 255, 255, 255, 0);
      clear(0, 0, 0); glMapGrid2f(4, 0, 1, 4, 0, 1); glColor3f(1, 1, 0); glEvalMesh2(GL_LINE, 0, 4, 0, 4); glDisable(GL_MAP2_VERTEX_3); want("surface as lines, hole", 30, 25, 0, 0, 0, 0); { unsigned char q[12]; int hit = 0; glReadPixels(59, 25, 3, 1, GL_RGB, GL_UNSIGNED_BYTE, q); for (i = 0; i < 3; i++) hit += q[i * 3] > 250; result("surface as lines", hit > 0, "no line"); }
      clear(0, 0, 0); glShadeModel(GL_SMOOTH); glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 2, &line[0][0]); glMap1f(GL_MAP1_COLOR_4, 0, 1, 4, 2, &shades[0][0]); glMap1f(GL_MAP1_NORMAL, 0, 1, 3, 2, &nn[0][0]); glEnable(GL_MAP1_VERTEX_3); glEnable(GL_MAP1_COLOR_4); glEnable(GL_MAP1_NORMAL); glLineWidth(3);
      glMapGrid1f(10, 0, 1); glEvalMesh1(GL_LINE, 0, 10); glLineWidth(1); glDisable(GL_MAP1_VERTEX_3); glDisable(GL_MAP1_COLOR_4); glDisable(GL_MAP1_NORMAL); glShadeModel(GL_FLAT); want("curve with colours", 70, 150, 127, 0, 127, 6); }
}

/* What only RealityEngine2 has. A line width of 100 and more in the trace says which test follows. */
static int part_ = 100;
static void part(const char *name) { glLineWidth(part_); printf("-- %d %s\n", part_++, name); fflush(stdout); glLineWidth(1); }
static void fill(int n, int r, int g, int b, int a) { int i; for (i = 0; i < n; i++) { in[i * 4] = r; in[i * 4 + 1] = g; in[i * 4 + 2] = b; in[i * 4 + 3] = a; } }
static void tex(GLenum target, int level, int size, int r, int g, int b, int a) { fill(size * size, r, g, b, a); glTexImage2D(target, level, GL_RGBA8_EXT, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); }
static void bigquad(float size, float s) { glEnable(GL_TEXTURE_2D); glColor4f(1, 1, 1, 1); glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(s, 0); glVertex2f(size, 0); glTexCoord2f(s, s); glVertex2f(size, size); glTexCoord2f(0, s); glVertex2f(0, size); glEnd(); glDisable(GL_TEXTURE_2D); }
static int has(const char *name) { return strstr((const char *)glGetString(GL_EXTENSIONS), name) != 0; }
static void extras(void)
{
    static GLfloat curve[] = {0, 0, -1, .25, -2, .5, -4, 1}; int i, x; char s[200];
    printf("extensions: %s\n", glGetString(GL_EXTENSIONS)); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    if (has("GL_SGIS_sharpen_texture")) {
    part("sharpen"); tex(GL_TEXTURE_2D, 0, 8, 128, 128, 128, 255); tex(GL_TEXTURE_2D, 1, 4, 64, 64, 64, 255); tex(GL_TEXTURE_2D, 2, 2, 64, 64, 64, 255); tex(GL_TEXTURE_2D, 3, 1, 64, 64, 64, 255);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_SHARPEN_SGIS);
    clear(0, 0, 0); bigquad(128, 1); want("sharpen 16 times", 60, 60, 192, 192, 192, 4); clear(0, 0, 0); bigquad(32, 1); want("sharpen 4 times", 16, 16, 160, 160, 160, 4); clear(0, 0, 0); bigquad(8, 1); want("sharpen, same size", 4, 4, 128, 128, 128, 4);
    glSharpenTexFuncSGIS(GL_TEXTURE_2D, 4, curve); clear(0, 0, 0); bigquad(32, 1); want("sharpen with a curve", 16, 16, 160, 160, 160, 4);
    part("sharpen colour"); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_SHARPEN_COLOR_SGIS); clear(0, 0, 0); bigquad(128, 1); want("sharpen colour", 60, 60, 192, 192, 192, 4);
    part("sharpen alpha"); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_SHARPEN_ALPHA_SGIS); clear(0, 0, 0); bigquad(128, 1); want("sharpen alpha", 60, 60, 128, 128, 128, 4);
    }
    if (has("GL_SGIS_detail_texture") && impact) { /* (only with mipmaps, only GL_ADD: from SGI's library) */
      static GLfloat full[] = {0, 0, -4, 1}, half[] = {0, 0, -4, .5}; int l, u, v, r, g;
      for (i = 0; i < 4; i++) tex(GL_TEXTURE_2D, i, 8 >> i, 100, 100, 100, 100); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      for (i = 0; i < 65536; i++) in[i * 4] = i & 255, in[i * 4 + 1] = i >> 8, in[i * 4 + 2] = 255, in[i * 4 + 3] = 255;
      glTexImage2D(GL_DETAIL_TEXTURE_2D_SGIS, 0, GL_RGBA8_EXT, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); glTexParameteri(GL_TEXTURE_2D, GL_DETAIL_TEXTURE_MODE_SGIS, GL_ADD); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_DETAIL_SGIS); glDetailTexFuncSGIS(GL_TEXTURE_2D, 2, full);
      for (l = 2; l <= 5; l++) { sprintf(s, "detail level %d", -l); part(s); glTexParameteri(GL_TEXTURE_2D, GL_DETAIL_TEXTURE_LEVEL_SGIS, -l); clear(0, 0, 0); bigquad(128, 1);
        for (i = 0; i < 4; i++) { x = 40 + 21 * i; u = ((2 * x + 1) << l) / 32 & 255; v = (141 << l) / 32 & 255; r = 100 + 2 * u - 255; g = 100 + 2 * v - 255; want(s, x, 70, r < 0 ? 0 : r > 255 ? 255 : r, g < 0 ? 0 : g > 255 ? 255 : g, 255, 4); } }
      part("detail half"); glDetailTexFuncSGIS(GL_TEXTURE_2D, 2, half); clear(0, 0, 0); bigquad(128, 1); if (!old) /* (5.3 sends a changed function no more) */ want("detail half", 60, 60, 94, 94, 223, 5); clear(0, 0, 0); bigquad(8, 1); want("detail, same size", 4, 4, 100, 100, 100, 2);
      if (!old) { /* (5.3 refuses this filter on the IMPACT) */ part("detail colour"); glDetailTexFuncSGIS(GL_TEXTURE_2D, 2, full); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_DETAIL_COLOR_SGIS); clear(0, 0, 0); bigquad(128, 1); want("detail colour", 60, 60, 87, 87, 255, 4); }
    }
    else if (has("GL_SGIS_detail_texture")) {
    part("detail"); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); tex(GL_TEXTURE_2D, 0, 8, 64, 64, 64, 255);
    fill(65536, 255, 255, 255, 255); for (i = 0; i < 65536; i++) if ((i & 15) >= 8) in[i * 4] = in[i * 4 + 1] = in[i * 4 + 2] = 0; /* (this board: only of 256 by 256) */
    glTexImage2D(GL_DETAIL_TEXTURE_2D_SGIS, 0, GL_RGBA8_EXT, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); glTexParameteri(GL_TEXTURE_2D, GL_DETAIL_TEXTURE_LEVEL_SGIS, -4); glTexParameteri(GL_TEXTURE_2D, GL_DETAIL_TEXTURE_MODE_SGIS, GL_MODULATE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_DETAIL_SGIS);
    { clear(0, 0, 0); bigquad(128, 1); want("detail, bright", 4, 60, 128, 128, 128, 4); want("detail, dark", 12, 60, 0, 0, 0, 4); want("detail, bright", 20, 60, 128, 128, 128, 4); want("detail, dark", 28, 60, 0, 0, 0, 4); }
    glTexParameteri(GL_TEXTURE_2D, GL_DETAIL_TEXTURE_LEVEL_SGIS, -3); clear(0, 0, 0); bigquad(128, 1); { want("detail, level -3", 8, 60, 128, 128, 128, 4); want("detail, level -3", 24, 60, 0, 0, 0, 4); }
    part("detail add"); glTexParameteri(GL_TEXTURE_2D, GL_DETAIL_TEXTURE_MODE_SGIS, GL_ADD); clear(0, 0, 0); bigquad(128, 1); want("detail, add", 8, 60, 255, 255, 255, 4); want("detail, add", 24, 60, 0, 0, 0, 4);
    part("detail curve"); { static GLfloat half[] = {0, 0, -4, .5}; glDetailTexFuncSGIS(GL_TEXTURE_2D, 2, half); } clear(0, 0, 0); bigquad(128, 1); want("detail with a curve", 8, 60, 192, 192, 192, 5);
    glDetailTexFuncSGIS(GL_TEXTURE_2D, 4, curve); clear(0, 0, 0); bigquad(32, 1); want("detail 4 times, add", 2, 16, 192, 192, 192, 6);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (impact && !has("GL_SGIS_detail_texture")) puts("(Solid IMPACT has no texture hardware, and SGI's library gives colour tables only to that: not checked)");
    else if (!old) { static unsigned char table[256 * 4]; for (i = 0; i < 256; i++) table[i * 4] = 255 - i, table[i * 4 + 1] = i, table[i * 4 + 2] = i / 2, table[i * 4 + 3] = 255;
      part("texture colour table"); glColorTableSGI(GL_TEXTURE_COLOR_TABLE_SGI, GL_RGBA8_EXT, 256, GL_RGBA, GL_UNSIGNED_BYTE, table); glEnable(GL_TEXTURE_COLOR_TABLE_SGI); tex(GL_TEXTURE_2D, 0, 8, 40, 100, 200, 255); clear(0, 0, 0); bigquad(128, 1); glDisable(GL_TEXTURE_COLOR_TABLE_SGI); want("texture colour table", 60, 60, 215, 100, 100, 3);
      { static struct { GLenum f, inner; const char *name; int c[4]; } t[] = {{GL_RGB, GL_RGB8_EXT, "RGB", {215, 100, 100, 255}}, {GL_LUMINANCE, GL_LUMINANCE8_EXT, "LUMINANCE", {80, 200, 144, 255}}, {GL_LUMINANCE_ALPHA, GL_LUMINANCE8_ALPHA8_EXT, "LUMINANCE_ALPHA", {80, 200, 144, 255}}, {GL_ALPHA, GL_ALPHA8_EXT, "ALPHA", {40, 100, 200, 255}}, {GL_LUMINANCE, GL_INTENSITY8_EXT, "INTENSITY", {80, 200, 144, 255}}};
        for (x = 0; x < 5; x++) { int n = x == 0 ? 3 : x == 2 ? 2 : 1, k; for (i = 0; i < 256; i++) for (k = 0; k < n; k++) table[i * n + k] = x == 0 ? k == 0 ? 255 - i : k == 1 ? i : i / 2 : k == 1 ? 255 : (i * 2) & 255;
          part(t[x].name); glColorTableSGI(GL_TEXTURE_COLOR_TABLE_SGI, t[x].inner, 256, t[x].f, GL_UNSIGNED_BYTE, table); glEnable(GL_TEXTURE_COLOR_TABLE_SGI); tex(GL_TEXTURE_2D, 0, 8, 40, 100, 200, 255); clear(0, 0, 0); bigquad(128, 1); glDisable(GL_TEXTURE_COLOR_TABLE_SGI); sprintf(s, "table %s", t[x].name); want(s, 60, 60, t[x].c[0], t[x].c[1], t[x].c[2], 3); } }
      part("table on luminance"); for (i = 0; i < 256; i++) table[i * 4] = 255 - i, table[i * 4 + 1] = i, table[i * 4 + 2] = i / 2, table[i * 4 + 3] = 255; glColorTableSGI(GL_TEXTURE_COLOR_TABLE_SGI, GL_RGBA8_EXT, 256, GL_RGBA, GL_UNSIGNED_BYTE, table); glEnable(GL_TEXTURE_COLOR_TABLE_SGI); fill(64, 40, 40, 40, 255); glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE8_EXT, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, in); clear(0, 0, 0); bigquad(128, 1); want("table on luminance", 60, 60, 215, 40, 20, 3);
      part("small table"); for (i = 0; i < 16; i++) table[i * 4] = 255 - i * 17, table[i * 4 + 1] = i * 17, table[i * 4 + 2] = i, table[i * 4 + 3] = 255; glColorTableSGI(GL_TEXTURE_COLOR_TABLE_SGI, GL_RGBA8_EXT, 16, GL_RGBA, GL_UNSIGNED_BYTE, table); tex(GL_TEXTURE_2D, 0, 8, 51, 102, 204, 255); clear(0, 0, 0); bigquad(128, 1); glDisable(GL_TEXTURE_COLOR_TABLE_SGI); want("small table", 60, 60, 204, 102, 12, 3); }
    if (old) { puts("(no filters and histograms in this library)"); part("end"); glPixelStorei(GL_UNPACK_ALIGNMENT, 4); return; }
    part("convolution"); { static GLfloat box3[9] = {.111111, .111111, .111111, .111111, .111111, .111111, .111111, .111111, .111111}; static GLfloat row[3] = {.25, .5, .25}; for (i = 0; i < 400; i++) in[i * 4] = in[i * 4 + 1] = in[i * 4 + 2] = i % 20 < 10 ? 0 : 255, in[i * 4 + 3] = 255;
      glConvolutionFilter2DEXT(GL_CONVOLUTION_2D_EXT, GL_LUMINANCE, 3, 3, GL_LUMINANCE, GL_FLOAT, box3); glEnable(GL_CONVOLUTION_2D_EXT); clear(0, 0, 1); glRasterPos2i(20, 20); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_CONVOLUTION_2D_EXT); s[0] = 0; for (x = 18; x < 42; x++) { unsigned char p[4]; glReadPixels(x, 25, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); sprintf(s + strlen(s), " %d", p[2]); } printf("row:%s\n", s);
      want("convolution, dark", 22, 25, 0, 0, 0, 2); want("convolution, edge", 28, 25, 85, 85, 85, 3); want("convolution, edge", 29, 25, 170, 170, 170, 3); want("convolution, smaller", 38, 25, 0, 0, 255, 0);
      part("separable"); glSeparableFilter2DEXT(GL_SEPARABLE_2D_EXT, GL_LUMINANCE, 3, 3, GL_LUMINANCE, GL_FLOAT, row, row); glEnable(GL_SEPARABLE_2D_EXT); clear(0, 0, 1); glRasterPos2i(20, 20); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_SEPARABLE_2D_EXT); want("separable, edge", 28, 25, 64, 64, 64, 3); want("separable, edge", 29, 25, 191, 191, 191, 3);
      part("coloured filter"); { static GLfloat c3[27], big7[49 * 4]; for (i = 0; i < 27; i++) c3[i] = i % 3 == 0 ? 1 / 9. : i % 3 == 1 ? (i / 3 == 4) : 0; glConvolutionFilter2DEXT(GL_CONVOLUTION_2D_EXT, GL_RGB, 3, 3, GL_RGB, GL_FLOAT, c3); clear(0, 0, 1); glRasterPos2i(20, 20); glEnable(GL_CONVOLUTION_2D_EXT); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_CONVOLUTION_2D_EXT); want("coloured filter", 28, 25, 85, 0, 0, 3); want("coloured filter", 29, 25, 170, 255, 0, 3);
        part("scale and bias after"); glPixelTransferf(GL_POST_CONVOLUTION_RED_SCALE_EXT, .5); glPixelTransferf(GL_POST_CONVOLUTION_BLUE_BIAS_EXT, .25); glRasterPos2i(20, 20); glEnable(GL_CONVOLUTION_2D_EXT); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_CONVOLUTION_2D_EXT); glPixelTransferf(GL_POST_CONVOLUTION_RED_SCALE_EXT, 1); glPixelTransferf(GL_POST_CONVOLUTION_BLUE_BIAS_EXT, 0); want("scale and bias after a filter", 29, 25, 85, 255, 64, 3);
        part("large filter"); for (i = 0; i < 196; i++) big7[i] = i == 24 * 4 || i == 24 * 4 + 3 || i == 25 * 4 + 1 || i == 26 * 4 + 2; glConvolutionFilter2DEXT(GL_CONVOLUTION_2D_EXT, GL_RGBA, 7, 7, GL_RGBA, GL_FLOAT, big7); clear(0, 0, 1); glRasterPos2i(20, 20); glEnable(GL_CONVOLUTION_2D_EXT); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_CONVOLUTION_2D_EXT); want("large filter", 26, 25, 0, 255, 255, 1); want("large filter", 27, 25, 255, 255, 255, 1); s[0] = 0; for (x = 20; x < 34; x++) { unsigned char p[4]; glReadPixels(x, 25, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); sprintf(s + strlen(s), " %d,%d,%d", p[0], p[1], p[2]); } printf("row:%s\n", s);
        } }
    part("histogram"); { static GLuint h[256 * 3]; static unsigned char mm[8]; glHistogramEXT(GL_HISTOGRAM_EXT, 256, GL_RGB, GL_FALSE); glEnable(GL_HISTOGRAM_EXT); fill(400, 40, 100, 200, 255); fill(100, 10, 20, 30, 255); glRasterPos2i(20, 20); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_HISTOGRAM_EXT); glGetHistogramEXT(GL_HISTOGRAM_EXT, GL_TRUE, GL_RGB, GL_UNSIGNED_INT, h);
      sprintf(s, "%d %d %d, %d %d %d", h[40 * 3], h[100 * 3 + 1], h[200 * 3 + 2], h[10 * 3], h[20 * 3 + 1], h[30 * 3 + 2]); result("histogram", h[40 * 3] == 300 && h[100 * 3 + 1] == 300 && h[200 * 3 + 2] == 300 && h[30] == 100 && h[61] == 100 && h[92] == 100, s);
      part("histogram of luminance"); { static GLuint l[32]; glHistogramEXT(GL_HISTOGRAM_EXT, 16, GL_LUMINANCE, GL_FALSE); glEnable(GL_HISTOGRAM_EXT); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glGetHistogramEXT(GL_HISTOGRAM_EXT, GL_FALSE, GL_LUMINANCE, GL_UNSIGNED_INT, l); sprintf(s, "%d %d", l[1], l[2]); result("histogram of luminance", l[1] == 100 && l[2] == 300, s); glCopyPixels(20, 20, 20, 20, GL_COLOR); glGetHistogramEXT(GL_HISTOGRAM_EXT, GL_TRUE, GL_LUMINANCE, GL_UNSIGNED_INT, l); glDisable(GL_HISTOGRAM_EXT); sprintf(s, "%d %d", l[1], l[2]); result("histogram goes on", step[0] ? l[1] + l[2] + l[0] + l[3] >= 800 : l[1] == 200 && l[2] == 600, s); }
      part("histogram as a sink"); { static GLuint l[1024 * 4]; clear(0, 0, 0); glHistogramEXT(GL_HISTOGRAM_EXT, 1024, GL_RGBA, GL_TRUE); glEnable(GL_HISTOGRAM_EXT); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_HISTOGRAM_EXT); want("histogram as a sink", 30, 30, 0, 0, 0, 0); glGetHistogramEXT(GL_HISTOGRAM_EXT, GL_TRUE, GL_RGBA, GL_UNSIGNED_INT, l); for (i = x = 0; i < 1024; i++) x += l[i * 4 + 3]; sprintf(s, "%d %d", l[1023 * 4 + 3], x); result("histogram of alpha", l[1023 * 4 + 3] == 400, s); }
      part("minmax"); glMinmaxEXT(GL_MINMAX_EXT, GL_RGB, GL_FALSE); glEnable(GL_MINMAX_EXT); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); glDisable(GL_MINMAX_EXT); glGetMinmaxEXT(GL_MINMAX_EXT, GL_TRUE, GL_RGB, GL_UNSIGNED_BYTE, mm); sprintf(s, "%d %d %d to %d %d %d", mm[0], mm[1], mm[2], mm[3], mm[4], mm[5]); result("minmax", mm[0] == 10 && mm[1] == 20 && mm[2] == 30 && mm[3] == 40 && mm[4] == 100 && mm[5] == 200, s); }
    part("end"); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}
/* In a window with several samples per pixel */
static int level(int x, int y) { unsigned char p[4]; glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); return p[0]; }
static void samples(void)
{
    int i, between = 0, bad_ = 0; char s[200]; GLint v[2]; glGetIntegerv(GL_SAMPLES_SGIS, v); glGetIntegerv(GL_SAMPLE_BUFFERS_SGIS, v + 1); printf("%d samples, %d buffers\n", v[0], v[1]);
    part("edges"); clear(0, 0, 0); glColor3f(1, 1, 1); glBegin(GL_TRIANGLES); glVertex2f(20, 20); glVertex2f(120, 20); glVertex2f(20, 60); glEnd(); s[0] = 0;
    for (i = 30; i < 50; i++) { int l = level(70, i); sprintf(s + strlen(s), " %d", l); between += l > 5 && l < 250; } result("smooth edge", between >= 1 && between < 4, s);
    part("shared edge"); clear(0, 0, 0); glBegin(GL_TRIANGLES); glVertex2f(20, 20); glVertex2f(120, 20); glVertex2f(20, 60); glVertex2f(120, 20); glVertex2f(120, 60); glVertex2f(20, 60); glEnd(); for (i = 25; i < 55; i++) bad_ += level(70, i) != 255; sprintf(s, "%d pixels", bad_); result("no seam between two triangles", !bad_, s);
    part("depth"); glEnable(GL_DEPTH_TEST); clear(0, 0, 0); glColor3f(1, 1, 1); box(20, 20, 50, 50, .5); glColor3f(1, 0, 0); box(20, 20, 100, 100, 0); glDisable(GL_DEPTH_TEST); want("depth, in front", 30, 30, 255, 255, 255, 0); want("depth, behind", 90, 30, 255, 0, 0, 0);
    part("half a pixel"); clear(0, 0, 0); glColor3f(1, 1, 1); glBegin(GL_QUADS); glVertex2f(20.5, 20); glVertex2f(40, 20); glVertex2f(40, 40); glVertex2f(20.5, 40); glEnd(); i = level(20, 30); sprintf(s, "%d", i); result("half a pixel", i >= 64 && i <= 191, s);
    part("alpha to mask"); glEnable(GL_SAMPLE_ALPHA_TO_MASK_SGIS); clear(0, 0, 0); glColor4f(1, 1, 1, .5); box(20, 20, 50, 50, 0); glDisable(GL_SAMPLE_ALPHA_TO_MASK_SGIS); i = level(40, 40); sprintf(s, "%d", i); result("alpha to mask", i >= 100 && i <= 155, s);
    part("mask"); glEnable(GL_SAMPLE_MASK_SGIS); glSampleMaskSGIS(.5, GL_FALSE); clear(0, 0, 0); glColor4f(1, 1, 1, 1); box(20, 20, 50, 50, 0); i = level(40, 40); sprintf(s, "%d", i); result("mask", i >= 100 && i <= 155, s); glSampleMaskSGIS(.5, GL_TRUE); box(20, 20, 50, 50, 0); i = level(40, 40); sprintf(s, "%d", i); result("mask and its opposite", i == 255, s); glDisable(GL_SAMPLE_MASK_SGIS); glSampleMaskSGIS(1, GL_FALSE);
    part("off"); glDisable(GL_MULTISAMPLE_SGIS); clear(0, 0, 0); glBegin(GL_TRIANGLES); glVertex2f(20, 20); glVertex2f(120, 20); glVertex2f(20, 60); glEnd(); glEnable(GL_MULTISAMPLE_SGIS); between = 0; for (i = 30; i < 50; i++) { int l = level(70, i); between += l > 5 && l < 250; } sprintf(s, "%d between", between); result("multisampling off", between == 0, s);
    part("pattern"); glSamplePatternSGIS(GL_2PASS_0_SGIS); glSamplePatternSGIS(GL_2PASS_1_SGIS); glSamplePatternSGIS(GL_4PASS_1_SGIS); glSamplePatternSGIS(GL_1PASS_SGIS); result("patterns", 1, "");
    part("line"); clear(0, 0, 0); glColor3f(1, 1, 1); glBegin(GL_LINES); glVertex2f(20, 20); glVertex2f(120, 50); glEnd(); s[0] = 0; for (i = 30; i < 41; i++) sprintf(s + strlen(s), " %d", level(70, i)); printf("line:%s\n", s);
    part("blend"); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); clear(1, 0, 0); glColor4f(0, 0, 1, .5); box(20, 20, 50, 50, 0); glDisable(GL_BLEND); want("blend", 40, 40, 128, 0, 128, 2);
    part("image"); clear(0, 0, 0); fill(400, 40, 100, 200, 255); glRasterPos2i(20, 20); glDrawPixels(20, 20, GL_RGBA, GL_UNSIGNED_BYTE, in); want("image", 30, 30, 40, 100, 200, 1); glRasterPos2i(60, 20); glCopyPixels(20, 20, 20, 20, GL_COLOR); want("copy", 70, 30, 40, 100, 200, 1);
    part("tag"); 
#ifdef GL_SGIX_tag_sample_buffer
    glTagSampleBufferSGIX();
#endif
    result("tag", 1, ""); part("end");
}
static void eyes(void) /* a stereo window: four buffers */
{
    static const GLenum one[4] = {GL_FRONT_LEFT, GL_BACK_LEFT, GL_FRONT_RIGHT, GL_BACK_RIGHT}; static const char *const name[4] = {"front left", "back left", "front right", "back right"};
    static const struct { GLenum e; const char *name; int in; } set[7] = {{GL_BACK, "BACK", 10}, {GL_FRONT, "FRONT", 5}, {GL_LEFT, "LEFT", 3}, {GL_RIGHT, "RIGHT", 12}, {GL_FRONT_AND_BACK, "FRONT_AND_BACK", 15}, {GL_BACK_RIGHT, "BACK_RIGHT", 8}, {GL_NONE, "NONE", 0}};
    int i, k; GLint v[3]; char s[60];
    glGetIntegerv(GL_STEREO, &v[0]); glGetIntegerv(GL_DRAW_BUFFER, &v[1]); glGetIntegerv(GL_READ_BUFFER, &v[2]); printf("stereo %d, draws %x, reads %x\n", v[0], v[1], v[2]); fflush(stdout);
    clear(1, 1, 0); for (i = 0; i < 4; i++) { glReadBuffer(one[i]); sprintf(s, "at the start: %s", name[i]); if (i & 1) want(s, 10, 10, 255, 255, 0, 0); }
    for (k = 0; k < 7; k++) {
        glDrawBuffer(GL_FRONT_AND_BACK); clear(0, 0, 0); glDrawBuffer(set[k].e); glColor3f(1, 0, 0); box(20, 20, 50, 50, 0);
        for (i = 0; i < 4; i++) { glReadBuffer(one[i]); sprintf(s, "%s: %s", set[k].name, name[i]); want(s, 40, 40, set[k].in >> i & 1 ? 255 : 0, 0, 0, 0); }
    }
    glDrawBuffer(GL_BACK_LEFT); clear(1, 0, 0); glDrawBuffer(GL_BACK_RIGHT); clear(0, 0, 1); glXSwapBuffers(dpy, win); glFinish();
    glReadBuffer(GL_FRONT_LEFT); want("swapped: left", 40, 40, 255, 0, 0, 0); glReadBuffer(GL_FRONT_RIGHT); want("swapped: right", 40, 40, 0, 0, 255, 0);
    for (i = 0; i < 4; i++) { glDrawBuffer(one[i]); clear(i == 0 || i == 3, i == 1 || i == 3, i == 2); } glFinish(); /* red, green, blue, yellow */
    XMoveWindow(dpy, win, 700, 300); XSync(dpy, False); glXWaitX(); sleep(1); /* (X moves only the left eye's buffers) */
    for (i = 0; i < 2; i++) { glReadBuffer(one[i]); sprintf(s, "moved: %s", name[i]); want(s, 40, 40, i == 0 || i == 3 ? 255 : 0, i == 1 || i == 3 ? 255 : 0, i == 2 ? 255 : 0, 0); }
}
/* All kinds of windows, for a trace: 1FD (IRIX 5.3) and 12B (6.5) describe them */
static XVisualInfo template;
static void kinds(void)
{
    static const int what[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_STEREO, GLX_SAMPLES_SGIS, GLX_BUFFER_SIZE, GLX_RED_SIZE, GLX_ALPHA_SIZE, GLX_DEPTH_SIZE, GLX_STENCIL_SIZE, GLX_ACCUM_RED_SIZE, GLX_LEVEL};
    int i, k, n, v; XVisualInfo *vi = XGetVisualInfo(dpy, 0, &template, &n); XSetWindowAttributes w; GLXContext c; Window at; XEvent e; GLint b[2];
    printf("visual rgb double stereo samples size red alpha depth stencil accum level: draws reads\n");
    for (i = 0; i < n; i++) {
        if (glXGetConfig(dpy, &vi[i], GLX_USE_GL, &v) || !v) continue;
        w.colormap = XCreateColormap(dpy, RootWindow(dpy, vi[i].screen), vi[i].visual, AllocNone); w.border_pixel = 0; w.event_mask = StructureNotifyMask; w.override_redirect = True;
        at = XCreateWindow(dpy, RootWindow(dpy, vi[i].screen), 700, 100, 64, 64, 0, vi[i].depth, InputOutput, vi[i].visual, CWBorderPixel | CWColormap | CWEventMask | CWOverrideRedirect, &w);
        XMapWindow(dpy, at); do XNextEvent(dpy, &e); while (e.type != MapNotify);
        c = glXCreateContext(dpy, &vi[i], 0, True); if (!c || !glXMakeCurrent(dpy, at, c)) { printf("kind %lx: no context\n", vi[i].visualid); continue; }
        glPointSize(100 + i); /* (finds the place in the trace) */ glGetIntegerv(GL_DRAW_BUFFER, &b[0]); glGetIntegerv(GL_READ_BUFFER, &b[1]);
        printf("kind %lx %d:", vi[i].visualid, i); for (k = 0; k < 11; k++) { v = 0; glXGetConfig(dpy, &vi[i], what[k], &v); printf(" %d", v); } printf(": %x %x\n", b[0], b[1]); fflush(stdout);
        glXMakeCurrent(dpy, None, 0); glXDestroyContext(dpy, c); XDestroyWindow(dpy, at);
    }
}
/* A window and a context in it; the numbers after GLX_DOUBLEBUFFER can be left out */
static GLXContext context(int *a, int count, int left)
{
    XVisualInfo *vi; XSetWindowAttributes w; GLXContext c; XEvent e; int n, i, b[20];
    if (!(vi = glXChooseVisual(dpy, DefaultScreen(dpy), a)) && count) for (i = 0; i < 2 && !vi; i++) for (n = count - 1; n >= 3 && !vi; n -= 2) {
        memcpy(b, a, n * sizeof *b); b[2] = i ? 1 : 8; b[n] = GLX_DOUBLEBUFFER; b[n + 1] = None; vi = glXChooseVisual(dpy, DefaultScreen(dpy), b); /* fewer things, then fewer shades */
    }
    if (!vi) return 0;
    glXGetConfig(dpy, vi, GLX_DOUBLEBUFFER, &doubled);
    w.colormap = XCreateColormap(dpy, RootWindow(dpy, vi->screen), vi->visual, AllocNone); w.border_pixel = 0; w.event_mask = StructureNotifyMask; w.override_redirect = True;
    win = XCreateWindow(dpy, RootWindow(dpy, vi->screen), left, 100, N, N, 0, vi->depth, InputOutput, vi->visual, CWBorderPixel | CWColormap | CWEventMask | CWOverrideRedirect, &w);
    XMapWindow(dpy, win); do XNextEvent(dpy, &e); while (e.type != MapNotify);
    c = glXCreateContext(dpy, vi, 0, True); glXMakeCurrent(dpy, win, c); old = strstr((const char *)glGetString(GL_VERSION), "5.3") != 0;
    plain = old && !strncmp((const char *)glGetString(GL_RENDERER), "IMPACT/1/1/0", 12) && !getenv("TEXTURES"); /* (for patch 1332, which draws them) */
    impact = strncmp((const char *)glGetString(GL_RENDERER), "IMPACT", 6) == 0;
    gr2 = strncmp((const char *)glGetString(GL_RENDERER), "GR", 2) == 0; unscaled = old && !gr2 && !impact && strncmp((const char *)glGetString(GL_RENDERER), "NEWPORT", 7) && strncmp((const char *)glGetString(GL_RENDERER), "LIGHT", 5);
    late = old && !strncmp((const char *)glGetString(GL_RENDERER), "NEWPORT", 7) && has("GL_EXT_texture_object");
    printf("%s, %s, visual %lx, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION), vi->visualid, doubled ? "double" : "single");
    glGetIntegerv(GL_RED_BITS, &b[0]); glGetIntegerv(GL_GREEN_BITS, &b[1]); glGetIntegerv(GL_BLUE_BITS, &b[2]); glGetIntegerv(GL_ALPHA_BITS, &b[3]); glGetIntegerv(GL_DEPTH_BITS, &b[4]); glGetIntegerv(GL_STENCIL_BITS, &stencils); glGetIntegerv(GL_ACCUM_RED_BITS, &b[5]);
    printf("     bits: %d %d %d %d, depth %d, stencil %d, accumulation %d\n", b[0], b[1], b[2], b[3], b[4], stencils, b[5]); fflush(stdout);
    for (i = 0; i < 3; i++) step[i] = b[i] < 8 ? 255 / ((1 << b[i]) - 1) + 1 : 0;
    if (!strncmp((const char *)glGetString(GL_RENDERER), "IMPACT/2/2/1", 12)) step[0] = step[1] = step[2] = 15; /* with 1 MB the library asks for textures of 4 bits a colour */
    glViewport(0, 0, N, N); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, N, 0, N, -1, 1); glMatrixMode(GL_MODELVIEW); glShadeModel(GL_FLAT); glDisable(GL_DITHER);
    return c;
}
int main(int argc, char **argv)
{
    int a[] = {GLX_RGBA, GLX_RED_SIZE, 8, GLX_DEPTH_SIZE, 16, GLX_STENCIL_SIZE, 1, GLX_ALPHA_SIZE, 1, GLX_ACCUM_RED_SIZE, 12, GLX_DOUBLEBUFFER, None};
    int m[] = {GLX_RGBA, GLX_RED_SIZE, 8, GLX_DEPTH_SIZE, 16, GLX_SAMPLE_BUFFERS_SGIS, 1, GLX_SAMPLES_SGIS, 4, None};
    int t[] = {GLX_RGBA, GLX_RED_SIZE, 8, GLX_DEPTH_SIZE, 16, GLX_STEREO, GLX_DOUBLEBUFFER, None};
    const char *groups = argc > 1 ? argv[1] : "rdctsam"; GLXContext c = 0;
    dpy = XOpenDisplay(0); if (!dpy) { printf("no display\n"); return 1; }
    if (strcmp(groups, "M") && strcmp(groups, "E") && strcmp(groups, "V") && !(c = context(a, 12, 100))) { printf("no visual\n"); return 1; }
    for (; *groups; groups++) if (plain && strchr("tx", *groups)) puts("     (no textures on this board)"); else switch (*groups) {
        case 'r': reads(); break; case 'd': draws(); break; case 'c': copies(); break; case 't': textures(); break; case 's': smooth(); break; case 'a': accum(); break; case 'm': modes(); break; case 'x': extras(); break;
        case 'K': marks = 1; break;
        case 'V': kinds(); return 0;
        case 'E': if (!context(t, 0, 400)) { printf("no stereo visual\n"); break; } eyes(); break;
        case 'M': if (!context(m, 0, 400)) { printf("no visual with several samples\n"); break; } samples(); break; }
    if (doubled) glXSwapBuffers(dpy, win); glFinish();
    printf("%d good, %d bad\n", good, bad); return bad != 0;
}
