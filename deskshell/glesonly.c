/*
 * libdeskshell-glesonly: LD_PRELOAD for Qt 6 apps on the PC desktop.
 *
 * Ubuntu Touch's Qt 6 is a desktop-OpenGL build, so some of its contexts
 * (QtWebEngine's shared context in Morph) ask EGL for desktop OpenGL. The
 * Android driver under libhybris has OpenGL ES only and answers
 * EGL_BAD_ATTRIBUTE; the app then has no config, its swaps fail and its
 * event loop stalls. Ask for OpenGL ES 3 instead: configs, the bound API and
 * the context attributes.
 */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

#define REAL(name) static __typeof__(name) *real; if (!real) real = dlsym(RTLD_NEXT, #name)
#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x40
#endif

static int debug = -1;
static void note(const char *what)
{
    if (debug < 0)
        debug = getenv("DESKSHELL_GLESONLY_DEBUG") != NULL;
    if (debug)
        fprintf(stderr, "glesonly: %s\n", what);
}

/* Was the API on this thread switched from desktop GL by us? Only those
 * contexts get rewritten. */
static __thread int redirected;

EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *a, EGLConfig *c, EGLint n, EGLint *num)
{
    REAL(eglChooseConfig);
    EGLint fixed[128];
    int i = 0;
    for (; a && a[i] != EGL_NONE; i += 2)
        if (i >= 126)
            return real(d, a, c, n, num); /* too long to copy: as is */
    for (i = 0; a && a[i] != EGL_NONE; i += 2) {
        fixed[i] = a[i];
        fixed[i + 1] = a[i + 1];
        if (a[i] == EGL_RENDERABLE_TYPE && (a[i + 1] & EGL_OPENGL_BIT)) {
            fixed[i + 1] = (a[i + 1] & ~EGL_OPENGL_BIT) | EGL_OPENGL_ES3_BIT;
            note("config: desktop GL -> ES 3");
        }
    }
    fixed[i] = EGL_NONE;
    return real(d, a ? fixed : a, c, n, num);
}

EGLBoolean eglBindAPI(EGLenum api)
{
    REAL(eglBindAPI);
    redirected = api == EGL_OPENGL_API;
    if (redirected) {
        note("bind: desktop GL -> ES");
        api = EGL_OPENGL_ES_API;
    }
    return real(api);
}

EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *a)
{
    REAL(eglCreateContext);
    if (!redirected)
        return real(d, c, share, a);
    /* A desktop GL request (4.x, core profile...): ask for ES 3.0, keeping
     * only what ES understands. */
    EGLint fixed[64];
    int j = 0;
    for (int i = 0; a && a[i] != EGL_NONE && j < 56; i += 2) {
        switch (a[i]) {
        case EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR:
        case EGL_CONTEXT_MAJOR_VERSION_KHR:
        case EGL_CONTEXT_MINOR_VERSION_KHR:
            continue;
        case EGL_CONTEXT_FLAGS_KHR:
            fixed[j++] = a[i];
            fixed[j++] = a[i + 1] & EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR;
            continue;
        }
        fixed[j++] = a[i];
        fixed[j++] = a[i + 1];
    }
    fixed[j++] = EGL_CONTEXT_MAJOR_VERSION_KHR;
    fixed[j++] = 3;
    fixed[j++] = EGL_CONTEXT_MINOR_VERSION_KHR;
    fixed[j++] = 0;
    fixed[j] = EGL_NONE;
    note("context: desktop GL -> ES 3.0");
    return real(d, c, share, fixed);
}
