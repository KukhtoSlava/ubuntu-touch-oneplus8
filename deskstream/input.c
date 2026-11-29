/*
 * Remote pointer and keyboard as uinput devices.
 *
 * The names start with "deskstream": the patched system compositor keeps
 * such input from waking the phone panel, and the patched shell does not
 * count them as hardware keyboard/mouse on the phone screen.
 *
 * The pointer is relative and keeps its own idea of where the cursor is.
 * An absolute device does not work here: Mir maps absolute axes onto the
 * bounding box of the powered outputs but ignores its origin, and turns
 * absolute events into relative motion anyway; once the panel goes dark
 * (it leaves the box) or the cursor hits an edge, positions drift apart.
 * Instead the cursor is first pushed far right and down: the shell (Lomiri
 * moves its own cursor by the relative motion and keeps it on its screens)
 * leaves it in the desktop's bottom right corner, the rightmost screen. From there every move is an exact delta (the
 * patched system compositor gives deskstream devices flat 1:1 motion).
 * Pressing a button re-anchors (~60 ms), so a drift (another mouse moved
 * the cursor) never reaches a click.
 */
#include "input.h"

#include <errno.h>
#include <stdint.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

struct input {
    int ptr, kbd;
    int sw, sh;
    int x, y;      /* where the cursor is, desktop coordinates */
    int anchored;
    uint64_t anchored_at, moved_at, created_at;
    unsigned char keys[KEY_CNT / 8 + 1];
    unsigned buttons;
};

static uint64_t now_ms(void);

static const int button_codes[] = { BTN_LEFT, BTN_MIDDLE, BTN_RIGHT, BTN_SIDE,
                                    BTN_EXTRA };

static void emit(int fd, int type, int code, int value)
{
    struct input_event ev = { .type = type, .code = code, .value = value };
    if (write(fd, &ev, sizeof(ev)) < 0 && errno != EAGAIN)
        perror("input: write");
}

static void sync_dev(int fd)
{
    emit(fd, EV_SYN, SYN_REPORT, 0);
}

static int create(const char *name, int product, void (*setup)(int, void *),
                  void *arg)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        perror("input: /dev/uinput");
        return -1;
    }
    setup(fd, arg);
    struct uinput_setup us = { 0 };
    us.id.bustype = BUS_VIRTUAL;
    us.id.vendor = 0x1d6b; /* Linux Foundation */
    us.id.product = product;
    us.id.version = 1;
    snprintf(us.name, sizeof(us.name), "%s", name);
    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        perror("input: create");
        close(fd);
        return -1;
    }
    return fd;
}

static void setup_pointer(int fd, void *arg)
{
    (void)arg;
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    for (unsigned i = 0; i < sizeof(button_codes) / sizeof(*button_codes); i++)
        ioctl(fd, UI_SET_KEYBIT, button_codes[i]);
    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_RELBIT, REL_X);
    ioctl(fd, UI_SET_RELBIT, REL_Y);
    ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
    ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_POINTER);
}

/* Keys a remote client may press: the normal keyboard range, minus the
 * ones that control the phone itself (power, sleep, lock...). */
static int key_allowed(int code)
{
    if (code <= 0 || code > KEY_MICMUTE)
        return 0;
    switch (code) {
    case KEY_POWER: case KEY_SLEEP: case KEY_WAKEUP: case KEY_SUSPEND:
    case KEY_SCREENLOCK: case KEY_POWER2: /* KEY_COFFEE == KEY_SCREENLOCK */
        return 0;
    }
    return 1;
}

static void setup_keyboard(int fd, void *arg)
{
    (void)arg;
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_REP);
    for (int k = 1; k <= KEY_MICMUTE; k++)
        if (key_allowed(k))
            ioctl(fd, UI_SET_KEYBIT, k);
}

struct input *input_open(int screen_w, int screen_h)
{
    struct input *in = calloc(1, sizeof(*in));
    in->sw = screen_w;
    in->sh = screen_h;
    in->created_at = now_ms();
    in->ptr = create("deskstream-pointer", 1, setup_pointer, NULL);
    in->kbd = create("deskstream-keyboard", 2, setup_keyboard, NULL);
    if (in->ptr < 0 || in->kbd < 0) {
        input_close(in);
        return NULL;
    }
    return in;
}

void input_close(struct input *in)
{
    if (!in)
        return;
    input_release_all(in);
    if (in->ptr >= 0) {
        ioctl(in->ptr, UI_DEV_DESTROY);
        close(in->ptr);
    }
    if (in->kbd >= 0) {
        ioctl(in->kbd, UI_DEV_DESTROY);
        close(in->kbd);
    }
    free(in);
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

static void anchor(struct input *in)
{
    /* The first time twice: the shell drops a motion that starts off its
     * pointer screens and puts the cursor in the middle of the screen
     * instead. Corner pushes only act with a button held (window snapping),
     * and anchoring happens before a press, so nothing is triggered. The
     * pauses keep the compositor from merging a push with the next move. */
    for (int i = 0; i < (in->anchored ? 1 : 2); i++) {
        emit(in->ptr, EV_REL, REL_X, 1 << 20);
        emit(in->ptr, EV_REL, REL_Y, 1 << 20);
        sync_dev(in->ptr);
        usleep(20000);
    }
    /* The shell keeps its cursor within (right - 1, bottom - 1). */
    in->x = in->sw - 2;
    in->y = in->sh - 2;
    in->anchored = 1;
    in->anchored_at = now_ms();
}

void input_move(struct input *in, int x, int y)
{
    /* Same range as the shell, or edge moves would put us out of step. */
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > in->sw - 2) x = in->sw - 2;
    if (y > in->sh - 2) y = in->sh - 2;
    /* Also at the start of every new burst of movement: the shell drops
     * motion while its pointer is not enabled (a screen that just
     * appeared, ~2 s) and may move its cursor itself, which would put us
     * out of step. The jump to the corner is invisible: the desktop draws
     * no cursor of its own, the viewer's is the cursor. */
    uint64_t t = now_ms();
    if (!in->anchored || (!in->buttons && t - in->moved_at > 300))
        anchor(in);
    in->moved_at = t;
    if (x == in->x && y == in->y)
        return;
    if (x != in->x)
        emit(in->ptr, EV_REL, REL_X, x - in->x);
    if (y != in->y)
        emit(in->ptr, EV_REL, REL_Y, y - in->y);
    sync_dev(in->ptr);
    in->x = x;
    in->y = y;
}

void input_button(struct input *in, int button, int down)
{
    if (button < 0 || button >= (int)(sizeof(button_codes) / sizeof(*button_codes)))
        return;
    unsigned bit = 1u << button;
    if (!!(in->buttons & bit) == !!down)
        return;
    if (down && !in->buttons) {
        /* Re-anchor before every click: wherever the tracked position may
         * have drifted, the click lands where the viewer pointed. */
        int x = in->x, y = in->y;
        anchor(in);
        input_move(in, x, y);
        usleep(20000);
    }
    in->buttons ^= bit;
    emit(in->ptr, EV_KEY, button_codes[button], !!down);
    sync_dev(in->ptr);
}

void input_wheel(struct input *in, int dx, int dy)
{
    if (dy)
        emit(in->ptr, EV_REL, REL_WHEEL, -dy);
    if (dx)
        emit(in->ptr, EV_REL, REL_HWHEEL, dx);
    if (dx || dy)
        sync_dev(in->ptr);
}

void input_key(struct input *in, int code, int down)
{
    if (!key_allowed(code))
        return;
    int held = in->keys[code / 8] & (1 << (code % 8));
    if (!!held == !!down)
        return;
    in->keys[code / 8] ^= 1 << (code % 8);
    emit(in->kbd, EV_KEY, code, !!down);
    sync_dev(in->kbd);
}

void input_release_all(struct input *in)
{
    for (int b = 0; b < 5; b++)
        if (in->buttons & (1u << b))
            input_button(in, b, 0);
    for (int k = 0; k < KEY_CNT; k++)
        if (in->keys[k / 8] & (1 << (k % 8)))
            input_key(in, k, 0);
}
