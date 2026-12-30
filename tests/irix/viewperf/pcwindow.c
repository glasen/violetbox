/* Viewperf's window on the PC, without a window: its tk/aux calls on Mesa's processor renderer. Gives the pictures the boards are compared with. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glx.h>
#include <stdio.h>
#include <stdlib.h>
static int w_ = 700, h_ = 700; static unsigned mode_; static XVisualInfo vis_;
unsigned auxGetDisplayMode(void) { return mode_; }
void auxInitDisplayMode(unsigned m) { mode_ = m; }
void auxInitDisplayModePolicy(unsigned m) {}
unsigned auxInitDisplayModeID(int i) { return 1; }
void auxInitPosition(int x, int y, int w, int h) { w_ = w; h_ = h; }
unsigned auxInitWindow(char* title) {
    EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, 0);
    EGLint want[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
    EGLint size[] = {EGL_WIDTH, w_, EGL_HEIGHT, h_, EGL_NONE}; EGLConfig c; EGLint n = 0;
    if (!eglInitialize(d, 0, 0) || !eglChooseConfig(d, want, &c, 1, &n) || !n) { fprintf(stderr, "no EGL\n"); exit(1); }
    eglBindAPI(EGL_OPENGL_API);
    EGLSurface s = eglCreatePbufferSurface(d, c, size); EGLContext x = eglCreateContext(d, c, 0, 0);
    if (!eglMakeCurrent(d, s, s, x)) { fprintf(stderr, "no context\n"); exit(1); }
    glViewport(0, 0, w_, h_); return 1;
}
void auxQuit(void) { exit(0); }
void auxSwapBuffers(void) { glFinish(); }
Display* auxXDisplay(void) { static char room[4096]; return (Display*)room; }
Window auxXWindow(void) { return 1; }
XVisualInfo* auxXVisual(void) { return &vis_; }
void glXSwapBuffers(Display* d, GLXDrawable w) { glFinish(); }
void GetEnvironment(void* info) {}
void PrintEnvironment(void* info) {}
void NullEnvironmentData(void* info) {}
void FreeEnvironmentData(void* info) {}
