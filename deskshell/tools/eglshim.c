/* eglshim: LD_PRELOAD tracer for EGL calls (debugging Qt 6 apps on hybris). */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

#define REAL(name) static __typeof__(name) *real; if (!real) real = dlsym(RTLD_NEXT, #name)

static void attrs(const EGLint *a)
{
    for (; a && *a != EGL_NONE; a += 2)
        fprintf(stderr, " %#x=%#x", a[0], a[1]);
}

EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *a, EGLConfig *c, EGLint n, EGLint *num)
{
    REAL(eglChooseConfig);
    EGLBoolean r = real(d, a, c, n, num);
    fprintf(stderr, "EGLSHIM[%d] eglChooseConfig(dpy %p) ->%d num %d err %#x:", getpid(), d, r,
            num ? *num : -1, eglGetError());
    attrs(a);
    fprintf(stderr, "\n");
    return r;
}

EGLBoolean eglInitialize(EGLDisplay d, EGLint *maj, EGLint *min)
{
    REAL(eglInitialize);
    EGLBoolean r = real(d, maj, min);
    fprintf(stderr, "EGLSHIM[%d] eglInitialize(%p) -> %d (%d.%d)\n", getpid(), d, r,
            maj ? *maj : 0, min ? *min : 0);
    return r;
}

EGLDisplay eglGetDisplay(EGLNativeDisplayType n)
{
    REAL(eglGetDisplay);
    EGLDisplay d = real(n);
    fprintf(stderr, "EGLSHIM[%d] eglGetDisplay(%p) -> %p\n", getpid(), (void *)n, d);
    return d;
}

EGLDisplay eglGetPlatformDisplay(EGLenum p, void *n, const EGLAttrib *a)
{
    REAL(eglGetPlatformDisplay);
    EGLDisplay d = real(p, n, a);
    fprintf(stderr, "EGLSHIM[%d] eglGetPlatformDisplay(%#x, %p) -> %p\n", getpid(), p, n, d);
    return d;
}

EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w, const EGLint *a)
{
    REAL(eglCreateWindowSurface);
    EGLSurface s = real(d, c, w, a);
    fprintf(stderr, "EGLSHIM[%d] eglCreateWindowSurface(dpy %p, cfg %p) -> %p err %#x\n", getpid(),
            d, c, s, eglGetError());
    return s;
}
