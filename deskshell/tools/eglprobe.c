/* eglprobe: how many EGL window configs a Wayland client gets, through
 * eglGetDisplay(wl_display) (what Qt 5 does) and through
 * eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_EXT) (Qt 6). */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <stdio.h>
#include <wayland-client.h>

static void probe(const char *how, EGLDisplay d)
{
    EGLint maj = 0, min = 0;
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, &maj, &min)) {
        printf("%s: no display / init failed (0x%x)\n", how, eglGetError());
        return;
    }
    printf("%s: EGL %d.%d vendor %s\n", how, maj, min, eglQueryString(d, EGL_VENDOR));
    struct { const char *name; EGLint surf, rt, alpha, depth; } t[] = {
        { "window ES2 a0", EGL_WINDOW_BIT, EGL_OPENGL_ES2_BIT, 0, 24 },
        { "window ES3 a8", EGL_WINDOW_BIT, 0x40, 8, 24 },
        { "window ES2 a8 d0", EGL_WINDOW_BIT, EGL_OPENGL_ES2_BIT, 8, 0 },
        { "pbuffer ES2", EGL_PBUFFER_BIT, EGL_OPENGL_ES2_BIT, 0, 0 },
        { "pbuffer ES3", EGL_PBUFFER_BIT, 0x40, 0, 0 },
        { "pbuffer ES3 a8 d24", EGL_PBUFFER_BIT, 0x40, 8, 24 },
        { "window|pbuffer ES3", EGL_WINDOW_BIT | EGL_PBUFFER_BIT, 0x40, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        EGLint attrs[] = { EGL_SURFACE_TYPE, t[i].surf, EGL_RENDERABLE_TYPE, t[i].rt,
                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                           EGL_ALPHA_SIZE, t[i].alpha, EGL_DEPTH_SIZE, t[i].depth, EGL_NONE };
        EGLint n = -1;
        EGLBoolean ok = eglChooseConfig(d, attrs, NULL, 0, &n);
        printf("  %-20s configs: %d (ok %d, err 0x%x)\n", t[i].name, n, ok, eglGetError());
    }
    eglTerminate(d);
}

int main(void)
{
    struct wl_display *wl = wl_display_connect(NULL);
    if (!wl) {
        printf("no wayland display\n");
        return 1;
    }
    probe("eglGetDisplay", eglGetDisplay((EGLNativeDisplayType)wl));
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (gpd)
        probe("eglGetPlatformDisplayEXT", gpd(EGL_PLATFORM_WAYLAND_EXT, wl, NULL));
    else
        printf("no eglGetPlatformDisplayEXT\n");
    typedef EGLDisplay (*gpd15_t)(EGLenum, void *, const EGLAttrib *);
    gpd15_t gpd15 = (gpd15_t)eglGetProcAddress("eglGetPlatformDisplay");
    if (gpd15)
        probe("eglGetPlatformDisplay (EGL 1.5)", gpd15(0x31D8 /* EGL_PLATFORM_WAYLAND_KHR */, wl, NULL));
    else
        printf("no eglGetPlatformDisplay\n");
    printf("client extensions: %s\n", eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS));
    return 0;
}
